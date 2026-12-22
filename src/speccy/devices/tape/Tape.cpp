/*

ESPectrum, a Sinclair ZX Spectrum emulator for Espressif ESP32 SoC

Copyright (c) 2023, 2024 Víctor Iborra [Eremus] and 2023 David Crespo [dcrespo3d]
https://github.com/EremusOne/ZX-ESPectrum-IDF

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

#include "app/LastRun.h"
#include <stdio.h>
#include <vector>
#include <string>
#include <inttypes.h>
#include "miniz/miniz.h"
// #include "rom/miniz.h"

using namespace std;

#include "Tape.h"
#include "speccy/machines/Next/NextReg.h"
#include "speccy/machines/Timex.h"
#include "speccy/machines/If2.h"
#include "speccy/machines/Sam/Sam.h"
#include "speccy/machines/Lynx/LynxTape.h"
#include "fs/FileUtils.h"
#include "speccy/z80/CPU.h"
#include "speccy/video/Video.h"
#include "ui/OSDMain.h"
#include "app/Config.h"
#include "speccy/core/Snapshot.h"
#include "app/messages.h"
#include "speccy/z80/z80.h"
#include "app/Debug.h"
#include "TapeWear.h"
#include "app/SnapPack.h"
#include "speccy/core/Rzx.h"
#include "drivers/sound/pwm_audio.h"

#include "picomp3lib/music_file.h"

wav_t Tape::wav;
uint32_t Tape::wav_offset = 0;
// WAV: guest T already played when Stop() stopped the deck, so Play() resumes
// there (the Enterprise remote stops the tape between the header and the data
// chunk; a restart from the start fed EXOS the header again = Cassette CRC error).
static uint64_t wavElapsed = 0;

uint32_t Tape:: mp3_read = 0;

FIL Tape::tape;
FIL Tape::cswBlock;
string Tape::tapeFileName = "none";
int Tape::tapeFileType = TAPE_FTYPE_EMPTY;
uint8_t Tape::tapeStatus = TAPE_STOPPED;
uint8_t Tape::SaveStatus = SAVE_STOPPED;
uint8_t Tape::romLoading = false;
bool Tape::tapeAutoPlay = false;
uint8_t Tape::tapeEarBit;
std::vector<TapeBlock> Tape::TapeListing;
int Tape::tapeCurBlock;
int Tape::tapeNumBlocks;
uint32_t Tape::tapebufByteCount;
uint32_t Tape::tapePlayOffset;
size_t Tape::tapeFileSize;

// Tape timing values
uint16_t Tape::tapeSyncLen;
uint16_t Tape::tapeSync1Len;
uint16_t Tape::tapeSync2Len;
uint16_t Tape::tapeBit0PulseLen; // lenght of pulse for bit 0
uint16_t Tape::tapeBit1PulseLen; // lenght of pulse for bit 1
uint16_t Tape::tapeBit0PulseLen2; // 2nd pulse for bit 0 (PZX asymmetric)
uint16_t Tape::tapeBit1PulseLen2; // 2nd pulse for bit 1 (PZX asymmetric)
uint16_t Tape::tapeHdrLong;  // Header sync lenght in pulses
uint16_t Tape::tapeHdrShort; // Data sync lenght in pulses
uint32_t Tape::tapeBlkPauseLen; 
// The tape clock, in 3.5 MHz T-states: every pulse length in TAP/TZX/PZX/CSW is in
// those units. A SAM Coupe runs at 6 MHz, so its T-states are scaled by 7/12 —
// one place, so Play / Read / the snapshot restore all agree.
static inline uint64_t tapeClock() {
    const uint64_t t = CPU::global_tstates + CPU::tstates;
    return Z80Ops::isSam || Config::romSet == R_LYNX128 ? t * 7 / 12 : Z80Ops::isEnt || Z80Ops::isLynx ? t * 7 / 8 : t;   // 6 MHz / 4 MHz CPUs to 3.5 MHz T
}
static inline uint32_t tapeFrameT() {
    return Z80Ops::isSam || Config::romSet == R_LYNX128 ? CPU::statesInFrame * 7 / 12 : Z80Ops::isEnt || Z80Ops::isLynx ? CPU::statesInFrame * 7 / 8 : CPU::statesInFrame;
}

uint32_t Tape::tapeNext;
uint8_t Tape::tapeLastByteUsedBits = 8;
uint8_t Tape::tapeEndBitMask;

uint8_t Tape::tapePhase = TAPE_PHASE_STOPPED;

uint8_t Tape::tapeCurByte;
uint64_t Tape::tapeStart;
uint16_t Tape::tapeHdrPulses;
uint32_t Tape::tapeBlockLen;
uint8_t Tape::tapeBitMask;

uint16_t Tape::nLoops;
uint16_t Tape::loopStart;
uint32_t Tape::loop_tapeBlockLen;
uint32_t Tape::loop_tapebufByteCount;
bool Tape::loop_first = false;

uint16_t Tape::callSeq = 0;
int Tape::callBlock;

int Tape::CSW_SampleRate;
int Tape::CSW_PulseLenght;
uint8_t Tape::CSW_CompressionType;
uint32_t Tape::CSW_StoredPulses;

 // GDB vars
uint32_t Tape::totp;
uint8_t Tape::npp;
uint16_t Tape::asp;
uint32_t Tape::totd;
uint8_t Tape::npd;
uint16_t Tape::asd;
uint32_t Tape::curGDBSymbol;
uint8_t Tape::curGDBPulse;
uint8_t Tape::GDBsymbol;
uint8_t Tape::nb;
uint8_t Tape::curBit;
bool Tape::GDBEnd = false;
Symdef* Tape::SymDefTable = nullptr;
uint16_t Tape::SymDefTableSize = 0;

void Tape::FreeSymDefTable() {
    if (SymDefTable) {
        for (int i = 0; i < SymDefTableSize; i++)
            delete[] SymDefTable[i].PulseLenghts;
        delete[] SymDefTable;
        SymDefTable = nullptr;
        SymDefTableSize = 0;
    }
}

// ── Worn tape: "the recorder is chewing the tape" ─────────────────────────────
//
// Config::tape_wear (Storage > Tape > Tape wear, Off/Light/Medium/Heavy) plays
// the tape as if it were stretched, creased and shedding oxide. The model is
// src/speccy/devices/tape/TapeWear.h — firmware-free, so tools/tapewear_test.cpp can drive it on a
// host; what lives here is the glue it cannot have: reading Config, freezing the
// ear bit, and the ONE hook at the bottom of Tape::Read's do-loop, which is what
// makes every format that plays through that state machine (TAP, TZX including
// GDB and CSW, PZX) worn by construction. WAV/MP3 return before the loop and get
// dropouts only, through wearAudio().
//
// Fast load is IGNORED while this is on (fastLoadOn() below): the ROM trap fills
// the block straight out of the file without ever generating a pulse, so a worn
// tape with fast load would be a worn tape that always loads perfectly. The menu
// greys the "Fast tape load" row rather than silently disagreeing with it.

static tapewear::State wear;
static uint8_t  wearFrozenBit = 0;         // level the head was on when it lifted
static uint64_t wearAudioLast = 0;         // WAV/MP3 path: last T-state seen

// True while the phase carries recorded signal. A fault in a pause or a tail is
// inaudible and invisible, and one 1-second pause "pulse" would spend the whole
// fault budget in a single step.
static inline bool wearSignalPhase() {
    switch (Tape::tapePhase) {
        case TAPE_PHASE_STOPPED:
        case TAPE_PHASE_END:
        case TAPE_PHASE_PAUSE:
        case TAPE_PHASE_PAUSE_GDB:
        case TAPE_PHASE_TAIL:
        case TAPE_PHASE_TAIL_GDB:
            return false;
        default:
            return true;
    }
}

static void wearReset() {
    wear.reset(Config::tape_wear, (uint32_t)(tapeClock()));
    wearAudioLast = tapeClock();
    wearFrozenBit = Tape::tapeEarBit;
}

static uint32_t wearPulse(uint32_t next) {
    const uint8_t was = wear.evtKind;
    wear.sync(Config::tape_wear);
    bool freeze = false;
    // pulseFedback, NOT pulse: Tape::Read stores our result back into the very
    // `tapeNext` it passes in, and a pilot tone reuses it for thousands of pulses.
    // See the comment on it — wearing our own output again is an exponential runaway.
    const uint32_t out = wear.pulseFedback(next, wearSignalPhase(), freeze);
#if TAPE_WEAR_TRACE
    if (wear.evtKind && !was)
        Debug::log("[WEAR] %s %u us  blk=%d phase=%d",
                   wear.evtKind == tapewear::FAULT_DROP ? "drop" : "lurch",
                   (unsigned)((wear.evtLeft * 2) / 7), (int)Tape::tapeCurBlock,
                   (int)Tape::tapePhase);
#endif
    if (freeze) {
        // The head has nothing against it: the level simply stops moving. The
        // frozen level is the one the tape was on when contact was lost, so the
        // loader sees one very long pulse and then the signal resumes mid-block.
        if (was == tapewear::FAULT_NONE) wearFrozenBit = Tape::tapeEarBit;
        Tape::tapeEarBit = wearFrozenBit;
    }
    return out;
}

static void wearAudio() {
    const uint8_t was = wear.evtKind;
    if (!wear.sync(Config::tape_wear)) return;
    const uint64_t now = tapeClock();
    const uint64_t d = now - wearAudioLast;
    wearAudioLast = now;
    if (wear.audio(d > tapewear::MAX_PULSE_T ? 0u : (uint32_t)d)) {
        if (was == tapewear::FAULT_NONE) wearFrozenBit = Tape::tapeEarBit;
        Tape::tapeEarBit = wearFrozenBit;
    }
}

// Fast load and tape wear are mutually exclusive — see the note above. The menu
// and Config::load() both keep the pair from ever being set, so the wear test is a
// backstop: an NVS written by a build older than 2026-09-20 can still carry both.
static inline bool fastLoadOn() {
    // RZX playback: every IN comes from the file, so the trap's direct memory
    // fill would be the one thing in the frame the recording never saw.
    return Config::flashload && Config::tape_wear == 0 && Rzx::mode == 0;
}

#define my_max(a,b) (((a) > (b)) ? (a) : (b))
#define my_min(a,b) (((a) < (b)) ? (a) : (b))
#define BUF_SIZE 1024

int Tape::inflateCSW(int blocknumber, long startPos, long data_length) {

    char destFileName[32]; // Nombre del archivo descomprimido
    uint8_t s_inbuf[BUF_SIZE];
    uint8_t s_outbuf[BUF_SIZE];
    FIL pOutfile;
    z_stream stream;

    // printf(CONFIG_DIR "/.csw%04d.tmp\n",blocknumber);

    snprintf(destFileName, sizeof(destFileName), "/tmp/.csw%04d.tmp", blocknumber);

    // Move to input file compressed data position
    f_lseek(&tape, startPos);

    // Open output file.
    if (FR_OK != f_open(&pOutfile, destFileName, FA_WRITE | FA_CREATE_ALWAYS)) {
        // TODO:
        printf("Failed opening output file!\n");
        return EXIT_FAILURE;
    }

    // Init the z_stream
    memset(&stream, 0, sizeof(stream));
    stream.next_in = s_inbuf;
    stream.avail_in = 0;
    stream.next_out = s_outbuf;
    stream.avail_out = BUF_SIZE;

    // Decompression.
    uint infile_remaining = data_length;

    // Borrow video RAM pages 5+7 as inflate dictionary (32KB contiguous).
    uint8_t *dict = MemESP::ram[5].direct();
    VIDEO::SaveRect.store_ram(dict, TINFL_LZ_DICT_SIZE);
    memset(dict, 0, TINFL_LZ_DICT_SIZE);

    if (inflateInit(&stream, dict)) {
        printf("inflateInit() failed!\n");
        return EXIT_FAILURE;
    }

    for ( ; ; ) {

        int status;
        if (!stream.avail_in) {

            // Input buffer is empty, so read more bytes from input file.
            uint n = my_min(BUF_SIZE, infile_remaining);
            UINT br;
            if (f_read(&tape, s_inbuf, n, &br) != FR_OK || br != n) {
                printf("Failed reading from input file!\n");
                return EXIT_FAILURE;
            }

            stream.next_in = s_inbuf;
            stream.avail_in = n;

            infile_remaining -= n;

        }

        status = inflate(&stream, Z_SYNC_FLUSH);

        if ((status == Z_STREAM_END) || (!stream.avail_out)) {
            // Output buffer is full, or decompression is done, so write buffer to output file.
            uint n = BUF_SIZE - stream.avail_out;
            UINT bw;
            if (f_write(&pOutfile, s_outbuf, n, &bw) != FR_OK && bw != n) {
                printf("Failed writing to output file!\n");
                return EXIT_FAILURE;
            }
            stream.next_out = s_outbuf;
            stream.avail_out = BUF_SIZE;
        }

        if (status == Z_STREAM_END)
            break;
        else if (status != Z_OK) {
            printf("inflate() failed with status %i!\n", status);
            return EXIT_FAILURE;
        }

    }

    if (inflateEnd(&stream) != Z_OK) {
        printf("inflateEnd() failed!\n");
        return EXIT_FAILURE;
    }

    f_close(&pOutfile);

    // printf("Total input bytes: %u\n", (mz_uint32)stream.total_in);
    // printf("Total output bytes: %u\n", (mz_uint32)stream.total_out);
    // printf("Success.\n");

    VIDEO::SaveRect.restore_ram(dict, TINFL_LZ_DICT_SIZE);

    return EXIT_SUCCESS;

}

void (*Tape::GetBlock)() = &Tape::TAP_GetBlock;

void StopRealPlayer(void) {
    Config::real_player = false;
#ifdef LOAD_WAV_PIO
    pcm_audio_in_stop();
#endif
}

// Every machine whose ROM the in-ROM trap and the loader snapshots were made for.
// Shared by the two gates below, which differ only in what tape wear does to them.
static inline bool tapeFastMachineOk() {
    // Spectrum Next: fast load is available in every mode. Where NextZXOS's
    // divMMC tape trap is armed our in-ROM trap yields to it (Z80_JLS.cpp, the
    // CP A trap) — it would otherwise steal the Browser's .tapein blocks — and
    // takes over only when the OS gives the load back to the deck (menu "Tape
    // Loader", no .tapein: Z80::next_os_tape_decline). So the deck must stay
    // STOPPED after a mount here too, or it spools past the header.
    return Config::arch != A_ALF && Config::arch != A_SAM && Config::arch != A_ENT && Config::arch != A_LYNX &&
           Config::romSet != R_ZX81P && Config::romSet != R_48K_CS &&
           Config::romSet != R_128K_CS && !If2::live();   // a cartridge is not the 48K ROM
}

// Load tape file (.wav, .tap, .tzx)
bool Tape::flashloadAvailable() {
    // SAM Coupe: its own trap on the ROM 3.0 loader (Sam::tapeTrap) — not the
    // Spectrum one, so it is not in tapeFastMachineOk (which also gates the
    // Spectrum loader snapshots of autoRunAvailable).
    return fastLoadOn() && (tapeFastMachineOk() || Config::arch == A_SAM);
}

bool Tape::fastLoadEnabled() { return fastLoadOn(); }

uint32_t Tape::samEdgeWaitT() {
    if (tapeStatus != TAPE_LOADING || tapeFileType == TAPE_FTYPE_WAV || tapeFileType == TAPE_FTYPE_MP3 ||
        tapeFileType == TAPE_FTYPE_EMPTY) return 0;
    const uint64_t cur = tapeClock() - tapeStart;
    if (cur >= tapeNext) return 0;
    const uint64_t left = ((uint64_t)tapeNext - cur) * 12 / 7;
    return left > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)left;
}

bool Tape::autoRunAvailable() {
    // Tape wear ignores the in-ROM TRAP but must NOT disable the AUTO-RUN, and the
    // loader snapshot itself says why: it resumes at 0x0038 with HL=0x053F (the
    // return address LD-BYTES pushes at 0x055E), IX/DE/A' set up for the 17-byte
    // header — an interrupt taken INSIDE LD-BYTES, i.e. "LOAD \"\" has been typed and
    // the ROM is waiting for the tape". On RET it executes the CP A at 0x056A and
    // arrives at 0x056B, which is where the trap fires AND where the real pilot-tone
    // search begins. With the trap suppressed it simply reads the tape, which is
    // exactly what a worn tape needs. Gating this on wear left the machine at the
    // BASIC prompt with the tape spooling past the header: "loading never starts".
    //
    // Hence the `|| tape_wear`: since 2026-09-20 turning wear on also turns Config::
    // flashload OFF (resolveConstraints, so the menu row cannot claim a fast load
    // that cannot happen), and reading the flag alone here would have taken the
    // auto-run down with it — the same bug, by a different route. The cost is that
    // with wear on the auto-run cannot be declined; a launch always types LOAD "",
    // which is what launching a game means.
    // ATM-Turbo: the loader snapshots map MemESP::rom[] banks, which this machine's
    // memory manager does not use — the in-ROM trap still works (its 48 BASIC keeps
    // the Sinclair LD-BYTES addresses), only the auto-typed LOAD "" is off.
    // Spectrum Next: no loader snapshot either (loader128 would only reset the
    // machine — a reboot of the personality); LOAD "" is typed by the user.
    return (Config::flashload || Config::tape_wear != 0) && tapeFastMachineOk() &&
           Config::arch != A_ATM && Config::arch != A_NEXT;
}

void Tape::LoadTape(const string& mFile_) {
    if (!FileUtils::fsMount) {
        OSD::osdCenteredMsg(OSD_TAPE_LOAD_ERR, LEVEL_WARN);
        return;
    }
    string mFile = mFile_;
    // The flashload path below runs FileZ80::loader48()/loader128(), which call
    // ESPectrum::reset() → Tape::LoadRemembered(). LoadRemembered() overwrites
    // FileUtils::TAP_Path with the directory of the *previously* remembered tape
    // (Config::tape_file). Without restoring it, the *_Open() calls that follow
    // would prepend that stale directory to the new file name and fail to open
    // (e.g. "/old/dir/" + "newfile.tap"). Snapshot it here and restore before each
    // open so the new tape always loads from the folder the caller selected.
    const string savedTapPath = FileUtils::TAP_Path;
    StopRealPlayer();
    CSW_Close();
    EPTE_Close();
    if (FileUtils::hasMP3extension(mFile)) {
        string keySel = mFile.substr(0,1);
        mFile.erase(0, 1);
        Tape::Stop();
        // Read and analyze tap file
        Tape::MP3_Open(mFile);
        ESPectrum::TapeNameScroller = 0;
        if (Config::arch != A_ENT && Config::arch != A_LYNX) Tape::Play();     // Enterprise: the remote starts the deck, on the Lynx its motor
    } else if (FileUtils::hasWAVextension(mFile)) {
        string keySel = mFile.substr(0,1);
        mFile.erase(0, 1);
        Tape::Stop();
        // Read and analyze tap file
        Tape::WAV_Open(mFile);
        ESPectrum::TapeNameScroller = 0;
        if (Config::arch != A_ENT && Config::arch != A_LYNX) Tape::Play();     // Enterprise: the remote (Dave #B5) starts the deck
    } else if (FileUtils::hasEPTextension(mFile) ||
               (FileUtils::hasTAPextension(mFile) && Tape::isEpteFile(FileUtils::TAP_Path + mFile.substr(1)))) {
        // Enterprise tape (EPTE): pulses for Dave #B6, the EP's remote starts it.
        mFile.erase(0, 1);
        FileUtils::TAP_Path = savedTapPath;
        Tape::Stop();
        Tape::EPTE_Open(mFile);
        ESPectrum::TapeNameScroller = 0;
#if LYNX_ROM
    } else if (Config::arch == A_LYNX && FileUtils::hasTZXextension(mFile)) {
        // ROM-format recordings become a Lynx .tap; any other tape is played as pulses.
        mFile.erase(0, 1);
        Tape::Stop();
        if (tapeFileType != TAPE_FTYPE_EMPTY) { f_close(&tape); tapeFileType = TAPE_FTYPE_EMPTY; }
        if (const char* data = LynxTape::fromTzx(FileUtils::TAP_Path + mFile)) Tape::EPTE_Open(mFile, data);
        else Tape::TZX_Open(mFile);
        ESPectrum::TapeNameScroller = 0;
#endif
    } else if (FileUtils::hasTAPextension(mFile)) {
        string keySel = mFile.substr(0,1);
        mFile.erase(0, 1);
        // Flashload .tap if needed — see Tape::flashloadAvailable().
        // SAM Coupe: no loader snapshot — reset and type LOAD "" (Sam::launchTape).
        if ((keySel == "R") && Config::arch == A_SAM) Sam::launchTape();
        if ((keySel == "R") && Tape::autoRunAvailable()) {
                OSD::notify(OSD_TAPE_FLASHLOAD, LEVEL_INFO, 700);
                uint8_t OSDprev = VIDEO::OSD;
                if (Config::isTc2068())
                    FileZ80::loaderTc2068();
                else if (Z80Ops::is48)
                    FileZ80::loader48();
                else
                    FileZ80::loader128();
                // Put something random on FRAMES SYS VAR as recommended by Mark Woodmass
                // https://skoolkid.github.io/rom/asm/5C78.html
                MemESP::writebyte(0x5C78,rand() % 256);
                MemESP::writebyte(0x5C79,rand() % 256);            

                if (Config::ram_file != NO_RAM_FILE) {
                    Config::ram_file = NO_RAM_FILE;
                }
                Config::last_ram_file = NO_RAM_FILE;

                if (OSDprev) {
                    VIDEO::OSD = OSDprev;
                    VIDEO::Draw_OSD43 = VIDEO::BottomBorder_OSD;
                    ESPectrum::TapeNameScroller = 0;
                }    
        }
        FileUtils::TAP_Path = savedTapPath; // undo any LoadRemembered() clobber from flashload reset
        Tape::Stop();
        // Read and analyze tap file
        Tape::TAP_Open(mFile);
        ESPectrum::TapeNameScroller = 0;
    } else if (FileUtils::hasTZXextension(mFile)) {
        string keySel = mFile.substr(0,1);
        mFile.erase(0, 1);
        // Flashload .tzx if needed
        if ((keySel == "R") && Config::arch == A_SAM) Sam::launchTape();
        if ((keySel == "R") && Tape::autoRunAvailable()) {
                OSD::notify(OSD_TAPE_FLASHLOAD, LEVEL_INFO, 700);
                uint8_t OSDprev = VIDEO::OSD;
                if (Config::isTc2068())
                    FileZ80::loaderTc2068();
                else if (Z80Ops::is48)
                    FileZ80::loader48();
                else
                    FileZ80::loader128();
                MemESP::writebyte(0x5C78,rand() % 256);
                MemESP::writebyte(0x5C79,rand() % 256);

                if (Config::ram_file != NO_RAM_FILE) {
                    Config::ram_file = NO_RAM_FILE;
                }
                Config::last_ram_file = NO_RAM_FILE;

                if (OSDprev) {
                    VIDEO::OSD = OSDprev;
                    VIDEO::Draw_OSD43 = VIDEO::BottomBorder_OSD;
                    ESPectrum::TapeNameScroller = 0;
                }
        }
        FileUtils::TAP_Path = savedTapPath; // undo any LoadRemembered() clobber from flashload reset
        Tape::Stop();
        // Read and analyze tzx file
        Tape::TZX_Open(mFile);
        ESPectrum::TapeNameScroller = 0;
    } else if (FileUtils::hasPZXextension(mFile)) {
        string keySel = mFile.substr(0,1);
        mFile.erase(0, 1);
        // Flashload .pzx if needed
        if ((keySel == "R") && Tape::autoRunAvailable()) {
                OSD::notify(OSD_TAPE_FLASHLOAD, LEVEL_INFO, 700);
                uint8_t OSDprev = VIDEO::OSD;
                if (Config::isTc2068())
                    FileZ80::loaderTc2068();
                else if (Z80Ops::is48)
                    FileZ80::loader48();
                else
                    FileZ80::loader128();
                MemESP::writebyte(0x5C78,rand() % 256);
                MemESP::writebyte(0x5C79,rand() % 256);

                if (Config::ram_file != NO_RAM_FILE) {
                    Config::ram_file = NO_RAM_FILE;
                }
                Config::last_ram_file = NO_RAM_FILE;

                if (OSDprev) {
                    VIDEO::OSD = OSDprev;
                    VIDEO::Draw_OSD43 = VIDEO::BottomBorder_OSD;
                    ESPectrum::TapeNameScroller = 0;
                }
        }
        FileUtils::TAP_Path = savedTapPath; // undo any LoadRemembered() clobber from flashload reset
        Tape::Stop();
        Tape::PZX_Open(mFile);
        ESPectrum::TapeNameScroller = 0;
    } else if (FileUtils::hasCSWextension(mFile)) {
        // CSW: pulses only, so no fast load. "R" still types LOAD "" through the
        // loader snapshot where one exists, and then the tape has to play — the
        // in-ROM trap that makes TAP/TZX/PZX work with the tape stopped never fires
        // for a CSW (Z80_JLS gates it on the block formats).
        string keySel = mFile.substr(0,1);
        mFile.erase(0, 1);
        bool autoRun = false;
        if ((keySel == "R") && Tape::autoRunAvailable()) {
                OSD::notify(OSD_TAPE_FLASHLOAD, LEVEL_INFO, 700);
                uint8_t OSDprev = VIDEO::OSD;
                if (Config::isTc2068())
                    FileZ80::loaderTc2068();
                else if (Z80Ops::is48)
                    FileZ80::loader48();
                else
                    FileZ80::loader128();
                MemESP::writebyte(0x5C78,rand() % 256);
                MemESP::writebyte(0x5C79,rand() % 256);

                if (Config::ram_file != NO_RAM_FILE) {
                    Config::ram_file = NO_RAM_FILE;
                }
                Config::last_ram_file = NO_RAM_FILE;

                if (OSDprev) {
                    VIDEO::OSD = OSDprev;
                    VIDEO::Draw_OSD43 = VIDEO::BottomBorder_OSD;
                    ESPectrum::TapeNameScroller = 0;
                }
                autoRun = true;
        }
        FileUtils::TAP_Path = savedTapPath; // undo any LoadRemembered() clobber from flashload reset
        Tape::Stop();
        Tape::CSW_Open(mFile);
        ESPectrum::TapeNameScroller = 0;
        // Play now only when the loader snapshot has typed LOAD "" already. Otherwise
        // the tape stays STOPPED until a loader polls the ear (TapePortRead's
        // auto-start): a CSW resumes where it stopped, so a tape spooling while the
        // user is still in a menu (NextZXOS Tape Loader) would be past its header.
        if (keySel == "R" && autoRun && Tape::tapeFileType == TAPE_FTYPE_CSW)
            Tape::Play();
    }
    else {
        OSD::osdCenteredMsg(OSD_TAPE_LOAD_ERR, LEVEL_WARN);
    }

    // "R" means RUN, and where NO fast path exists at all the only way to honour it
    // is the real tape: press Play, exactly as the flashload-off path does. It has
    // to be HERE rather than in the callers — the F5 browser and the web launcher
    // deliberately do not press Play, they rely on fast loading doing the work.
    //
    // The test is flashloadAvailable(), NOT autoRunAvailable(): where the in-ROM
    // trap works the tape must stay STOPPED. The trap fills the block straight from
    // the file and never needs the tape running, so pressing Play would only spool
    // it past the header while the user types LOAD "" — which is what an earlier cut
    // of this did on the TC2068 (hw 2026-09-12: "play=1" in the trace and the load
    // still failing).
    const bool runKey = !mFile_.empty() && mFile_[0] == 'R';
    const bool playFallback = runKey && Config::tape_autostart &&
        !Tape::flashloadAvailable() && Tape::tapeStatus == TAPE_STOPPED &&
        Tape::tapeFileType != TAPE_FTYPE_EMPTY && Tape::tapeFileType != TAPE_FTYPE_CSW &&
        Tape::tapeFileType != TAPE_FTYPE_EPTE &&
        Tape::tapeFileName != "none" &&   // CSW: started by its own branch / the auto-start
        Config::arch != A_SAM &&          // SAM: Sam::portIn starts it when LOAD polls
        Config::arch != A_ENT &&          // Enterprise: the remote (Dave #B5 bits 6-7) starts it
        Config::arch != A_LYNX;           // Lynx: the motor bit of its port 80
#if TIMEX_PORT_TRACE
    // "the tape does nothing" has four possible causes and they are indistinguishable
    // from the screen: the caller asked for L not R, auto-start is off, flashload's
    // auto-run took it, or the file never opened. Say which.
    Debug::log("[TMXLD] LoadTape key=%c autostart=%d flAvail=%d ftype=%d blocks=%d "
               "name=%s -> play=%d",
               mFile_.empty() ? '?' : mFile_[0], (int)Config::tape_autostart,
               (int)Tape::flashloadAvailable(), (int)Tape::tapeFileType,
               (int)Tape::tapeNumBlocks, Tape::tapeFileName.c_str(), (int)playFallback);
#endif
    if (playFallback) Tape::Play();
    LastRun::note(Tape::tapeFileName);   // quick-slot name suggestion
#if TIMEX_PORT_TRACE
    if (Config::isTc2068())
        Debug::log("[TMXLD] LoadTape exit: pc=%04X hsr=%02X dec=%02X ex=%d mmu=%u "
                   "curBlock=%d flashload=%d",
                   (unsigned)Z80::getRegPC(), (unsigned)Timex::hsr,
                   (unsigned)VIDEO::timex_port_ff, (int)Timex::exromSel,
                   (unsigned)g_timex_mmu, (int)Tape::tapeCurBlock,
                   (int)Config::flashload);
#endif
}

void Tape::Init() {
    CSW_Close();
    EPTE_Close();
    f_close(&tape);
    tapeFileType = TAPE_FTYPE_EMPTY;
}

// Take the tape out — the F8 verb of the tape browser, i.e. the counterpart of
// LoadTape rather than of Stop. Everything a mounted tape owns goes: the file
// handles (a TZX may still hold the inflated CSW block open), the TZX symbol
// tables, the block listing's heap, and — the part a plain close would miss —
// Config::tape_file, or the next F11 / boot would re-mount through
// LoadRemembered() exactly what the user just ejected. Deliberately NOT saved
// here: Config::save() is the caller's (the menu already saves on the way out,
// and an eject is cheap to repeat).
void Tape::Eject() {
    Stop();
    StopRealPlayer();
    FreeSymDefTable();
    if (cswBlock.obj.fs) f_close(&cswBlock);
    CSW_Close();
    EPTE_Close();
    f_close(&tape);
    tapeFileType = TAPE_FTYPE_EMPTY;
    tapeFileName = "none";
    tapeCurBlock = 0;
    tapeNumBlocks = 0;
    tapeFileSize = 0;
    tapebufByteCount = 0;
    tapePlayOffset = 0;
    TapeListing.clear();
    std::vector<TapeBlock>().swap(TapeListing);   // free the heap, not just the size
    Config::tape_file = "";
    ESPectrum::TapeNameScroller = 0;
}

// Re-mount the tape remembered in Config::tape_file, so a tape survives an F11
// reset / power-cycle the same way a mounted TRD disk does (ESPectrum::reset()
// otherwise wipes Tape::tapeFileName). Only TAP/TZX/PZX/CSW are remembered. Loads
// with a non-"R" key so flashload never fires here (that would re-run the loader
// and trash the freshly-reset machine state). Never auto-plays: auto-start applies
// only to a fresh load through the file manager, not to a reset/boot re-mount —
// the tape comes back STOPPED and the runtime heuristic starts it when the guest
// polls (a tape rolling right after reset is wrong, and pins F8 stats to tape mode).
void Tape::LoadRemembered() {
    if (Config::real_player) return;
    if (!FileUtils::fsMount) return;
    string full = Config::tape_file;
    if (full.empty() || full == "none") return;
    if (!FileUtils::hasTAPextension(full) &&
        !FileUtils::hasTZXextension(full) &&
        !FileUtils::hasPZXextension(full) &&
        !FileUtils::hasCSWextension(full) &&
        !FileUtils::hasEPTextension(full) &&
        !(Config::arch == A_ENT && FileUtils::hasWAVextension(full))) return;
    size_t slash = full.rfind('/');
    if (slash == string::npos) return;
    // A remembered "USB:/..." tape must wait for the stick to enumerate (boot
    // runs this before the first tuh_task pump) or the probe fails early.
    if (!FileUtils::waitVolumeReady(full)) return;
    // Verify the file still exists before handing it to LoadTape, which would
    // otherwise pop an OSD error during a silent boot/reset re-mount. Use the
    // heap-backed fopen2 (not a stack FIL — the core stack is only 2 KB).
    FIL* probe = fopen2(full.c_str(), FA_READ);
    if (!probe) return;
    fclose2(probe);
    FileUtils::TAP_Path = full.substr(0, slash + 1);
    string name = full.substr(slash + 1);
    LoadTape("L" + name); // "L" = load only, never flashload (and never auto-play)
}

typedef struct INFO {
    char INFO[4];
} INFO_t;

typedef struct info {
    char info_id[4];
    uint32_t size;
} info_t;

typedef struct info_desc {
    const char FORB[5];
    const char* desc;
} info_desc_t;

static const info_desc_t info_descs[22] = {
 { "IARL",	"The location where the subject of the file is archived" },
 { "IART",	"The artist of the original subject of the file" },
 { "ICMS",	"The name of the person or organization that commissioned the original subject of the file" },
 { "ICMT",	"General comments about the file or its subject" },
 { "ICOP",	"Copyright information about the file" },
 { "ICRD",	"The date the subject of the file was created" },
 { "ICRP",	"Whether and how an image was cropped" },
 { "IDIM",	"The dimensions of the original subject of the file" },
 { "IDPI",	"Dots per inch settings used to digitize the file" },
 { "IENG",	"The name of the engineer who worked on the file" },
 { "IGNR",	"The genre of the subject" },
 { "IKEY",	"A list of keywords for the file or its subject" },
 { "ILGT",	"Lightness settings used to digitize the file" },
 { "IMED",	"Medium for the original subject of the file" },
 { "INAM",	"Title of the subject of the file (name)" },
 { "IPLT",	"The number of colors in the color palette used to digitize the file" },
 { "IPRD",	"Name of the title the subject was originally intended for" },
 { "ISB",	"Description of the contents of the file (subject)" },
 { "ISFT",	"Name of the software package used to create the file" },
 { "ISRC",	"The name of the person or organization that supplied the original subject of the file" },
 { "ISRF",	"The original form of the material that was digitized (source form)" },
 { "ITCH",	"The name of the technician who digitized the subject file" }
};


void Tape::WAV_Open(const string& name) {
    f_close(&tape);
    tapeFileType = TAPE_FTYPE_EMPTY;
    string fname = FileUtils::TAP_Path + name;
    if (f_open(&tape, fname.c_str(), FA_READ) != FR_OK) {
        OSD::osdCenteredMsg(OSD_TAPE_LOAD_ERR "\n" + fname + "\n", LEVEL_ERROR);
        return;
    }
    tapeFileSize = f_size(&tape);
    if (tapeFileSize == 0) return;
    
    tapeFileName = name;

    UINT rb;
    if (f_read(&tape, &wav, sizeof(wav_t), &rb) != FR_OK) {
        OSD::osdCenteredMsg(OSD_TAPE_LOAD_ERR "\n" + fname + "\n", LEVEL_ERROR);
        return;
    }
    if (strncmp("RIFF", wav.RIFF, 4) != 0 || strncmp("WAVEfmt ", wav.WAVEfmt, 8) != 0 || wav.h_size != 16) {
        OSD::osdCenteredMsg("Unexpected file header\n" + fname + "\n", LEVEL_ERROR);
        return;
    }
    if (wav.pcm != 1) {
        OSD::osdCenteredMsg("Unsupported file type (not PCM)\n" + fname + "\n", LEVEL_ERROR);
        return;
    }
    if (wav.ch != 1 && wav.ch != 2) {
        OSD::osdCenteredMsg("Unsupported number of chanels\n" + fname + "\n", LEVEL_ERROR);
        return;
    }
    if (wav.bit_per_sample != 8 && wav.bit_per_sample != 16) {
        OSD::osdCenteredMsg("Unsupported bitness\n" + fname + "\n", LEVEL_ERROR);
        return;
    }
    if (strncmp(wav.data, "LIST", 4) == 0) {
        char* sch = new char[wav.subchunk_size];
        UINT size;
        if (f_read(&tape, sch, wav.subchunk_size, &size) != FR_OK || size != wav.subchunk_size) {
            OSD::osdCenteredMsg("Unexpected end of file\n" + fname + "\n", LEVEL_ERROR);
            delete[] sch;
            return;
        }
        INFO_t* ch = (INFO_t*)sch;
        if (strncmp(ch->INFO, "INFO", 4) != 0) {
            OSD::osdCenteredMsg("Unexpected LIST section in the file\n" + fname + "\n", LEVEL_ERROR);
            delete[] sch;
            return;
        }
        delete sch;
    }
    tapeFileType = TAPE_FTYPE_WAV;
    wavElapsed = 0;
    wav_offset = f_tell(&tape);
    tapePlayOffset = wav_offset; // initial offset
    tapeNumBlocks = 1; // one huge block
    // Enterprise: a tape launch resets the machine with the tape in the deck.
    if (Config::arch == A_ENT) Config::tape_file = fname;
}

#define WORKING_SIZE        4000
///16000
#define RAM_BUFFER_LENGTH   2000
///6000

static unsigned char* working = 0;;
static music_file* mf = 0;
static int16_t* d_buff = 0;

extern "C" void osd_printf(const char* msg, ...);

struct free_ptr {
    uint8_t* p;
    size_t off;
};

static vector<free_ptr> free_ptrs;

extern "C" void* malloc2(size_t sz) {
	void* res = 0;
    for (auto it = free_ptrs.begin(); it != free_ptrs.end(); ++it) {
        free_ptr& fp = *it;
        if (sz + fp.off <= (16 << 10)) {
            res = fp.p + fp.off;
            fp.off += sz;
            break;
        }
    }
	if (!res) {
        char buf[16];
		snprintf(buf, 16, "E %d\n", sz);
		osd_printf(buf);
	}
	return res;
}

static bool revoke_ram_4_mp3 = false;

bool writeWavHeader(FIL* fo, uint32_t sample_rate, uint16_t num_channels)
{
    uint32_t val32;
    uint16_t val16;
    UINT written;

    // 0 RIFF
    val32 = 0x46464952;
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    // 4 cksize - to be written at end
    val32 = 0;
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    // 8 WAVE
    val32 = 0x45564157;
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    // 12 fmt
    val32 = 0x20746d66;
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    // 16 Subchunk1Size
    val32 = 16;
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    // 20 Audio format - PCM
    val16 = 1;
    if ((f_write(fo, &val16, sizeof(uint16_t), &written) != FR_OK) &&
        (written != sizeof(uint16_t)))
    {
        return false;
    }

    // 22 Number of channels
    if ((f_write(fo, &num_channels, sizeof(uint16_t), &written) != FR_OK) &&
        (written != sizeof(uint16_t)))
    {
        return false;
    }

    // 24 Sample rate
    if ((f_write(fo, &sample_rate, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    // 28 Byte rate per sec = num_channel * sample_rate * sample_size_in_bytes
    val32 = sample_rate * num_channels; /// * 2;
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    // 32 Block alignment
    val16 = (uint16_t)(num_channels); /// * 2);
    if ((f_write(fo, &val16, sizeof(uint16_t), &written) != FR_OK) &&
        (written != sizeof(uint16_t)))
    {
        return false;
    }

    // 34 Bits per sample
    val16 = 8; ///16;
    if ((f_write(fo, &val16, sizeof(uint16_t), &written) != FR_OK) &&
        (written != sizeof(uint16_t)))
    {
        return false;
    }

    // 36 data
    val32 = 0x61746164;
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    // 40 Size of data - write 0, then update at end
    val32 = 0;
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    return true;
}

bool updateWavHeader(FIL* fo, uint32_t num_samples, uint16_t num_channels)
{
    uint32_t val32;
    UINT written;

    if (f_lseek(fo, 4) != FR_OK)
        return false;

    val32 = 36 + num_samples * num_channels; /// * sizeof(int16_t);
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    if (f_lseek(fo, 40) != FR_OK)
        return false;

    val32 = num_samples * num_channels; /// * sizeof(int16_t);
    if ((f_write(fo, &val32, sizeof(uint32_t), &written) != FR_OK) &&
        (written != sizeof(uint32_t)))
    {
        return false;
    }

    return true;
}

void Tape::MP3_Open(const string& name) {
    f_close(&tape);
    tapeFileType = TAPE_FTYPE_EMPTY;
    string fname = FileUtils::TAP_Path + name;
    tapeFileName = fname + ".wav";
    if (f_open(&tape, tapeFileName.c_str(), FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        OSD::osdCenteredMsg(OSD_TAPE_LOAD_ERR "\n" + tapeFileName + "\n", LEVEL_ERROR);
    }

    if (!revoke_ram_4_mp3) {
        for (size_t i = 0; i < 2; ++i) {
            uint8_t* p = mem_desc_t::revoke_1_ram_page();
            if (p == 0) continue;
            free_ptr fp = { p , 0 };
            free_ptrs.push_back(fp);
        }
        revoke_ram_4_mp3 = true;
    }
    working = (uint8_t*) malloc2(WORKING_SIZE);
    d_buff = (int16_t*) malloc2(RAM_BUFFER_LENGTH * 2);
    mf = new music_file();

    if (!musicFileCreate(mf, fname.c_str(), working, WORKING_SIZE)) {
        OSD::osdCenteredMsg(OSD_TAPE_LOAD_ERR "\n" + fname + "\n", LEVEL_ERROR);
        delete mf;
        mf = 0;
        d_buff = 0;
        working = 0;
        for (auto it = free_ptrs.begin(); it != free_ptrs.end(); ++it)  {
            it->off = 0;
        }
        return;
    }

    FSIZE_t fz = f_size(&mf->fil);
    FSIZE_t lp = 0;
    uint32_t sample_rate = musicFileGetSampleRate(mf);
    uint16_t num_channels =  musicFileGetChannels(mf);
    writeWavHeader(&tape, sample_rate, num_channels);
    bool success = true;
    UINT num_samples, written = 0;
    OSD::progressDialog("Convert mp3 to wav", tapeFileName, 0, 0);
    do {
        success = musicFileRead(mf, d_buff, RAM_BUFFER_LENGTH, &mp3_read);
        FSIZE_t ip = f_tell(&mf->fil);
        if (ip < lp) break;
        lp = ip;
        OSD::progressDialog("Convert mp3 to wav", tapeFileName, lp * 100 / fz, 1);
        if (success && mp3_read) {
            num_samples += mp3_read / num_channels;
            int8_t* t = (int8_t*)d_buff;
            for (size_t i = 0; i < mp3_read; ++i) {
                t[i] = d_buff[i] >> 8;
            }
            if ((f_write(&tape, d_buff, mp3_read, &written) != FR_OK) || (written != mp3_read)) {
                osd_printf("Error in f_write\n");
                success = false;
            }
        } else {
            if (!success) {
                osd_printf("Error in mp3FileRead\n");
            } else {
                osd_printf("Convert to WAV passed\n");
            }
        }
    } while (success && mp3_read) ; /// && (total_dec_time / GetClockFrequency() < stop_time));
    OSD::progressDialog("Convert mp3 to wav", tapeFileName, 100, 2);
    OSD::osdCenteredMsg(
        "sample_rate: " + to_string(sample_rate) +
        "\nchannels: " + to_string(num_channels) +
        "; Press F6...\n",
        LEVEL_WARN,
        1000
    );
    if (success) {
        updateWavHeader(&tape, num_samples, num_channels);
    }
    if (mf) {
        musicFileClose(mf);
        delete mf;
        mf = 0;
        d_buff = 0;
        working = 0;
    }
    for (auto it = free_ptrs.begin(); it != free_ptrs.end(); ++it)  {
        it->off = 0;
    }
    WAV_Open(name + ".wav");
/*
    tapeFileName = name;
    tapeFileType = TAPE_FTYPE_MP3;
    tapePlayOffset = mf->file_offset;
    tapeNumBlocks = 1; // one huge block
*/
}

void Tape::TAP_Open(const string& name) {
    f_close(&tape);
    tapeFileType = TAPE_FTYPE_EMPTY;
    string fname = FileUtils::TAP_Path + name;
    if (f_open(&tape, fname.c_str(), FA_READ) != FR_OK) {
        OSD::osdCenteredMsg(OSD_TAPE_LOAD_ERR "\n" + fname + "\n", LEVEL_ERROR);
        return;
    }
    tapeFileSize = f_size(&tape);
    if (tapeFileSize == 0) return;

    tapeFileName = name;
    Config::tape_file = FileUtils::TAP_Path + name; // remember slot, re-mounted after F11/reboot

    Tape::TapeListing.clear(); // Clear TapeListing vector
    std::vector<TapeBlock>().swap(TapeListing); // free memory

    int tapeListIndex = 0;
    int tapeContentIndex = 0;
    int tapeBlkLen = 0;
    TapeBlock block;
    FIL* tape = &Tape::tape;
    do {
        // Analyze .tap file
        tapeBlkLen = (readByteFile(tape) | (readByteFile(tape) << 8));

        // printf("Analyzing block %d\n",tapeListIndex);
        // printf("    Block Len: %d\n",tapeBlockLen - 2);        

        // Read the flag byte from the block.
        // If the last block is a fragmented data block, there is no flag byte, so set the flag to 255
        // to indicate a data block.
        uint8_t flagByte;
        if (tapeContentIndex + 2 < tapeFileSize) {
            flagByte = readByteFile(tape);
        } else {
            flagByte = 255;
        }

        // Process the block depending on if it is a header or a data block.
        // Block type 0 should be a header block, but it happens that headerless blocks also
        // have block type 0, so we need to check the block length as well.
        if (flagByte == 0 && tapeBlkLen == 19) { // This is a header.

            // Block type (0 program / 1 number array / 2 character array / 3 code):
            // read to advance the file, the listing itself does not use it.
            readByteFile(tape);

            // Skip the filename.
            for (int i = 0; i < 10; i++) readByteFile(tape);

            f_lseek(tape, f_tell(tape) + 6);

            // Skip the checksum (not verified here).
            readByteFile(tape);

            if ((tapeListIndex & (TAPE_LISTING_DIV - 1)) == 0) {
                block.StartPosition = tapeContentIndex;
                TapeListing.push_back(block);
            }

        } else {

            // Get the block content length.
            int contentLength;
            if (tapeBlkLen >= 2) {
                // Normally the content length equals the block length minus two
                // (the flag byte and the checksum are not included in the content),
                // and the content starts at offset 3 (two byte block size + flag byte).
                contentLength = tapeBlkLen - 2;
            } else {
                // Fragmented data doesn't have a flag byte or a checksum, so its
                // content starts at offset 2 (two byte block size).
                contentLength = tapeBlkLen;
            }

            f_lseek(tape, f_tell(tape) + contentLength);

            // Skip the checksum (not verified here).
            readByteFile(tape);

            if ((tapeListIndex & (TAPE_LISTING_DIV - 1)) == 0) {
                block.StartPosition = tapeContentIndex;
                TapeListing.push_back(block);
            }

        }

        tapeListIndex++;
        
        tapeContentIndex += tapeBlkLen + 2;

    } while(tapeContentIndex < tapeFileSize);

    tapeCurBlock = 0;
    tapeNumBlocks = tapeListIndex;

    f_lseek(tape, 0);

    tapeFileType = TAPE_FTYPE_TAP;

    // Set tape timing values
    if (Config::tape_timing_rg) {

        tapeSyncLen = TAPE_SYNC_LEN_RG;
        tapeSync1Len = TAPE_SYNC1_LEN_RG;
        tapeSync2Len = TAPE_SYNC2_LEN_RG;
        tapeBit0PulseLen = TAPE_BIT0_PULSELEN_RG;
        tapeBit1PulseLen = TAPE_BIT1_PULSELEN_RG;
        tapeBit0PulseLen2 = TAPE_BIT0_PULSELEN_RG;
        tapeBit1PulseLen2 = TAPE_BIT1_PULSELEN_RG;
        tapeHdrLong = TAPE_HDR_LONG_RG;
        tapeHdrShort = TAPE_HDR_SHORT_RG;
        tapeBlkPauseLen = TAPE_BLK_PAUSELEN_RG;

    } else {

        tapeSyncLen = TAPE_SYNC_LEN;
        tapeSync1Len = TAPE_SYNC1_LEN;
        tapeSync2Len = TAPE_SYNC2_LEN;
        tapeBit0PulseLen = TAPE_BIT0_PULSELEN;
        tapeBit1PulseLen = TAPE_BIT1_PULSELEN;
        tapeBit0PulseLen2 = TAPE_BIT0_PULSELEN;
        tapeBit1PulseLen2 = TAPE_BIT1_PULSELEN;
        tapeHdrLong = TAPE_HDR_LONG;
        tapeHdrShort = TAPE_HDR_SHORT;
        tapeBlkPauseLen = TAPE_BLK_PAUSELEN; 

    }

}

uint32_t Tape::CalcTapBlockPos(int block) {

    int TapeBlockRest = block & (TAPE_LISTING_DIV -1);
    int CurrentPos = TapeListing[block / TAPE_LISTING_DIV].StartPosition;
    // printf("TapeBlockRest: %d\n",TapeBlockRest);
    // printf("Tapecurblock: %d\n",Tape::tapeCurBlock);

    f_lseek(&tape, CurrentPos);

    while (TapeBlockRest-- != 0) {
        uint16_t tapeBlkLen=(readByteFile(&tape) | (readByteFile(&tape) << 8));
        // printf("Tapeblklen: %d\n",tapeBlkLen);
        f_lseek(&tape, f_tell(&tape) + tapeBlkLen);
        CurrentPos += tapeBlkLen + 2;
    }

    return CurrentPos;

}

string Tape::tapeBlockReadData(int Blocknum) {

    int tapeContentIndex=0;
    int tapeBlkLen=0;
    string blktype;
    char buf[48];
    char fname[10];

    tapeContentIndex = Tape::CalcTapBlockPos(Blocknum);
    FIL* tape = &Tape::tape;
    // Analyze .tap file
    tapeBlkLen=(readByteFile(tape) | (readByteFile(tape) << 8));

    // Read the flag byte from the block.
    // If the last block is a fragmented data block, there is no flag byte, so set the flag to 255
    // to indicate a data block.
    uint8_t flagByte;
    if (tapeContentIndex + 2 < Tape::tapeFileSize) {
        flagByte = readByteFile(tape);
    } else {
        flagByte = 255;
    }

    // Process the block depending on if it is a header or a data block.
    // Block type 0 should be a header block, but it happens that headerless blocks also
    // have block type 0, so we need to check the block length as well.
    if (flagByte == 0 && tapeBlkLen == 19) { // This is a header.

        // Get the block type.
        uint8_t blocktype = readByteFile(tape);

        switch (blocktype) {
        case 0: 
            blktype = "Program      ";
            break;
        case 1: 
            blktype = "Number array ";
            break;
        case 2: 
            blktype = "Char array   ";
            break;
        case 3: 
            blktype = "Code         ";
            break;
        case 4: 
            blktype = "Data block   ";
            break;
        case 5: 
            blktype = "Info         ";
            break;
        case 6: 
            blktype = "Unassigned   ";
            break;
        default:
            blktype = "Unassigned   ";
            break;
        }

        // Get the filename.
        if (blocktype > 5) {
            fname[0] = '\0';
        } else {
            for (int i = 0; i < 10; i++) {
                fname[i] = readByteFile(tape);
            }
            fname[9]='\0';
        }
    } else {
        blktype = "Data block   ";
        fname[0]='\0';
    }
    snprintf(buf, sizeof(buf), "%04d %s %10s % 6d\n", Blocknum + 1, blktype.c_str(), fname, tapeBlkLen);
    return buf;
}

static int s_tapContBlock = -1;   // block TAP_ContinueFrom is playing, -1 none

static bool s_held = false;              // motorOff() left the pulse machine in the middle of a block

void Tape::Play() {
    s_held = false;

    if (tapeFileType != TAPE_FTYPE_MP3 && !tape.obj.fs) {
        OSD::osdCenteredMsg(OSD_TAPE_LOAD_ERR, LEVEL_ERROR);
        return;
    }

    if (VIDEO::OSD) VIDEO::OSD = 1;
    pzxFlashCont = false;
    tapFlashCont = false;
    s_tapContBlock = -1;

    if (tapeFileType == TAPE_FTYPE_CSW || tapeFileType == TAPE_FTYPE_EPTE) {
        // One pulse stream: resume where Stop() left it (rewinds after the end).
        if (!(tapeFileType == TAPE_FTYPE_CSW ? CSW_Play() : EPTE_Play())) { Stop(); return; }
        GDBEnd = false;
        Tape::tapeStatus = TAPE_LOADING;
        tapeStart = tapeClock();
        wearReset();
        return;
    }

    // Prepare current block to play
    switch(tapeFileType) {
        case TAPE_FTYPE_TAP:
            tapePlayOffset = CalcTapBlockPos(tapeCurBlock);
            GetBlock = &TAP_GetBlock;
            break;
        case TAPE_FTYPE_TZX:
            tapePlayOffset = CalcTZXBlockPos(tapeCurBlock);
            GetBlock = &TZX_GetBlock;
            break;
        case TAPE_FTYPE_PZX:
            tapePlayOffset = CalcPZXBlockPos(tapeCurBlock);
            GetBlock = &PZX_GetBlock;
            break;
        case TAPE_FTYPE_WAV:
            tapePlayOffset = tapeStart;
            GetBlock = &WAV_GetBlock;
            break;
        case TAPE_FTYPE_MP3:
            tapePlayOffset = tapeStart; /// TODO:
            GetBlock = &MP3_GetBlock;
            break;
    }

    // Init tape vars
    // TAP carries no polarity, so it takes Fuse's / PZX's: the level is LOW in a
    // pause and during the first pilot pulse, i.e. the data of a standard block
    // (odd pilot count) starts HIGH — what a PZX made from the same tape says.
    // It used to start HIGH, which only worked because the Issue-2 MIC feedback
    // inverted the tape on read; with that gone (Ports.cpp), polarity-sensitive
    // loaders (Wizball) need the real thing. TZX keeps its own levels.
    tapeEarBit = (tapeFileType == TAPE_FTYPE_TAP) ? 0 : 1;
    tapeBitMask = 0x80;
    tapeLastByteUsedBits = 8;
    tapeEndBitMask = 0x80;
    tapeBlockLen = 0;
    tapebufByteCount = 0;
    GDBEnd = false;

    // Get block data
    tapeCurByte = readByteFile(&tape);
    GetBlock();

    // Start loading
    Tape::tapeStatus = TAPE_LOADING;
    tapeStart = tapeClock();
    if (tapeFileType == TAPE_FTYPE_WAV) tapeStart -= wavElapsed;   // resume (u64 wrap is fine)

    wearReset();
}

void Tape::WAV_RewindTo0() {
    wavElapsed = 0;
    if (tapeFileType == TAPE_FTYPE_WAV && tapeStatus == TAPE_LOADING) tapeStart = tapeClock();
}

void Tape::WAV_GetBlock() {
}

void Tape::MP3_GetBlock() {
}

void Tape::TAP_GetBlock() {

    // Check end of tape
    if (tapeCurBlock >= tapeNumBlocks) {
        tapeCurBlock = 0;
        Stop();
        f_lseek(&tape, 0);
        return;
    }

    // Get block len and first byte of block
    tapeBlockLen += (tapeCurByte | (readByteFile(&tape) << 8)) + 2;
    tapeCurByte = readByteFile(&tape);
    tapebufByteCount += 2;

    // Set sync phase values
    tapePhase = TAPE_PHASE_SYNC;
    tapeNext = tapeSyncLen;
    if (tapeCurByte) tapeHdrPulses = tapeHdrShort;
    else tapeHdrPulses = tapeHdrLong;
}

// Enterprise fast load: run the deck ahead to the next change of the ear bit without
// guest time passing (the deck's start moves back), and say how many T that was.
// 0 = nothing to skip.
uint32_t Tape::fastEdge() {
    if (tapeStatus != TAPE_LOADING) return 0;
    const bool pulses = tapeFileType == TAPE_FTYPE_EPTE || tapeFileType == TAPE_FTYPE_CSW;
    if (!pulses && tapeFileType != TAPE_FTYPE_WAV) return 0;
    const uint8_t lvl = tapeEarBit;
    uint32_t dt = 0;
    while (dt < 200000 && tapeStatus == TAPE_LOADING) {
        uint32_t rem = 40;              // a WAV has no pulse length: walk it
        if (pulses) {
            const uint64_t cur = tapeClock() - tapeStart;
            rem = tapeNext > cur ? (uint32_t)(tapeNext - cur) : 1;
        }
        tapeStart -= rem;
        dt += rem;
        Read();
        if (tapeEarBit != lvl) break;
    }
    return dt;
}

// Everything but these stays in place over a stop. The file position tells whether
// somebody moved the tape in between (the block browser).
static uint64_t s_heldT;
static uint32_t s_heldPos;
static uint8_t  s_heldPhase, s_heldEar;

void Tape::motorOff() {
    const bool blocks = tapeStatus == TAPE_LOADING &&
        (tapeFileType == TAPE_FTYPE_TZX || tapeFileType == TAPE_FTYPE_PZX || tapeFileType == TAPE_FTYPE_TAP);
    s_heldT = tapeClock() - tapeStart;
    s_heldPhase = tapePhase;
    s_heldEar = tapeEarBit;
    s_heldPos = (uint32_t)f_tell(&tape);
    Stop(true);
    s_held = blocks;
}

void Tape::motorOn() {
    if (!s_held || (uint32_t)f_tell(&tape) != s_heldPos) { Play(); return; }
    s_held = false;
    tapePhase = s_heldPhase;
    tapeEarBit = s_heldEar;
    tapeStart = tapeClock() - s_heldT;
    tapeStatus = TAPE_LOADING;
    if (VIDEO::OSD) VIDEO::OSD = 1;
    wearReset();
}

void Tape::Stop(bool quiet) {
    s_held = false;
    // Only notify when an actual load was in progress. Stop() is also called as a
    // teardown step by LoadTape() (incl. the silent F11/boot re-mount via
    // LoadRemembered) — popping the OSD there put a spurious "Tape loading is
    // stopped" message on screen on every reset.
    if (tapeStatus == TAPE_LOADING) {
        if (!quiet) OSD::notify(" Tape loading is stopped ", LEVEL_INFO, 900);
        if (tapeFileType == TAPE_FTYPE_WAV) wavElapsed = tapeClock() - tapeStart;
    }
    tapeEarBit = 0;
    tapeStatus = TAPE_STOPPED;
    tapePhase = TAPE_PHASE_STOPPED;
    tapeAutoPlay = false;
    pzxFlashCont = false;
    tapFlashCont = false;
    s_tapContBlock = -1;
    // A JJ screen animation cut short (F11, a new tape) must not outlive the tape
    // it belonged to: the flag disables the ROM trap and the auto-start, and only
    // the animation's own end used to clear it — after an F11 mid-animation no
    // tape fast-loaded or auto-started again until F12.
    jjScreenAnimating = false;
    if (VIDEO::OSD) {
        VIDEO::OSD = 2;
    }
}

bool Tape::tapFlashCont = false;

// The ROM has just taken its share of a TAP block that carries more (Wizball: a
// 155-byte BASIC over a 35384-byte block, the rest read on by a loader through the
// ROM's LD-EDGE). On a real deck the tape simply runs on, so play the block from
// byte byteIdx (0 = flag), right where the ROM stopped reading.
void Tape::TAP_ContinueFrom(int block, uint32_t byteIdx) {
    tapeCurBlock = block;
    tapePlayOffset = CalcTapBlockPos(block);
    GetBlock = &TAP_GetBlock;
    tapeEarBit = 0;                       // pilot starts LOW (see Play)
    tapeBitMask = 0x80;
    tapeLastByteUsedBits = 8;
    tapeEndBitMask = 0x80;
    tapeBlockLen = 0;
    tapebufByteCount = 0;
    GDBEnd = false;
    pzxFlashCont = false;
    tapeCurByte = readByteFile(&tape);
    TAP_GetBlock();                       // tapeCurByte = flag, tapebufByteCount = 2
    for (uint32_t i = 0; i < byteIdx; i++) {
        tapeCurByte = readByteFile(&tape);
        tapebufByteCount++;
    }
    tapeEarBit ^= 1;                      // as SYNC2 -> DATA1
    tapePhase = TAPE_PHASE_DATA1;
    tapeNext = tapeCurByte & tapeBitMask ? tapeBit1PulseLen : tapeBit0PulseLen;
    tapeStatus = TAPE_LOADING;
    tapeStart = tapeClock();
    wearReset();
    tapFlashCont = true;
    s_tapContBlock = block;
}

// A flash loader that takes whole blocks (Cerikopik, JJ) while the tape PLAYS: if
// the deck is past the pilot of the current block (its data, tail or pause — e.g.
// the rest of a TAP block TAP_ContinueFrom left running), that block is not the
// one the loader is waiting for.
static bool flashSkipPlayingBlock() {
    if (Tape::tapeStatus != TAPE_LOADING) return true;
    bool past;
    switch (Tape::tapePhase) {
        case TAPE_PHASE_TAIL: case TAPE_PHASE_PAUSE:
            past = true; break;
        case TAPE_PHASE_SYNC1: case TAPE_PHASE_SYNC2: case TAPE_PHASE_DRB:
        case TAPE_PHASE_DATA1: case TAPE_PHASE_DATA2:
            past = (Tape::tapeCurBlock == s_tapContBlock); break;
        default:
            past = false; break;
    }
    if (!past) return true;
    s_tapContBlock = -1;
    if (Tape::tapeCurBlock >= Tape::tapeNumBlocks - 1) return false;
    Tape::tapeCurBlock++;
    return true;
}

// ── .pss (PSTP) ────────────────────────────────────────────────────────────────
// v1: u8 ver, u8 file type, u32 file size, u16 blocks, u16 current block,
// u8 status (1 = playing), u8 resumable, and when resumable the whole pulse
// machine: file position, T-states since tapeStart (u64), phase / bit state,
// the block's timing values, TZX loop and CALL state, the PZX symbol state.
static constexpr uint8_t TAPE_SNAP_VER = 1;

static bool tapePhaseResumable(uint8_t ph) {
    return ph != TAPE_PHASE_CSW && ph != TAPE_PHASE_GDB_PILOTSYNC && ph != TAPE_PHASE_GDB_DATA &&
           ph != TAPE_PHASE_TAIL_GDB && ph != TAPE_PHASE_PAUSE_GDB;
}

uint32_t Tape::snapSave(uint8_t* out) {
    SnapOut o(out);
    const bool playing = tapeStatus == TAPE_LOADING;
    const bool fmtOk = tapeFileType == TAPE_FTYPE_TAP || tapeFileType == TAPE_FTYPE_TZX ||
                       tapeFileType == TAPE_FTYPE_PZX;
    const bool resumable = playing && fmtOk && tapePhaseResumable(tapePhase) &&
                           !SymDefTable && !cswBlock.obj.fs && !pzxFlashCont && tape.obj.fs;
    o.u8(TAPE_SNAP_VER);
    o.u8((uint8_t)tapeFileType);
    o.u32((uint32_t)tapeFileSize);
    o.u16((uint16_t)tapeNumBlocks);
    o.u16((uint16_t)tapeCurBlock);
    o.u8(playing ? 1 : 0);
    o.u8(resumable ? 1 : 0);
    if (!resumable) return o.n;
    const uint64_t now = tapeClock();
    o.u32((uint32_t)f_tell(&tape));
    o.u64(now - tapeStart);   // Read() works modulo 2^64 as well
    o.u8(tapePhase); o.u8(tapeEarBit); o.u8(tapeCurByte); o.u8(tapeBitMask);
    o.u8(tapeLastByteUsedBits); o.u8(tapeEndBitMask);
    o.u16(tapeHdrPulses); o.u32(tapeNext); o.u32(tapeBlockLen); o.u32(tapebufByteCount);
    o.u32(tapePlayOffset); o.u32(tapeBlkPauseLen);
    o.u16(tapeSyncLen); o.u16(tapeSync1Len); o.u16(tapeSync2Len);
    o.u16(tapeBit0PulseLen); o.u16(tapeBit1PulseLen);
    o.u16(tapeBit0PulseLen2); o.u16(tapeBit1PulseLen2);
    o.u16(tapeHdrLong); o.u16(tapeHdrShort);
    o.u16(nLoops); o.u16(loopStart); o.u32(loop_tapeBlockLen); o.u32(loop_tapebufByteCount);
    o.u8(loop_first ? 1 : 0); o.u16(callSeq); o.u32((uint32_t)callBlock);
    o.u16(pzxPulseRep); o.u32(pzxPulseDur); o.u32(pzxPulseBlockEnd);
    for (int i = 0; i < PZX_MAX_PULSES; i++) o.u16(pzxS0[i]);
    for (int i = 0; i < PZX_MAX_PULSES; i++) o.u16(pzxS1[i]);
    o.u8(pzxP0); o.u8(pzxP1); o.u8(pzxCurSymPulse);
    o.u32(pzxBitCount); o.u16(pzxTailLen); o.u32(pzxDataBlockEnd);
    return o.n;
}

bool Tape::snapLoad(const uint8_t* in, uint32_t n) {
    SnapIn s(in, n);
    if (s.u8() < 1) return false;
    const uint8_t  type   = s.u8();
    const uint32_t size   = s.u32();
    const uint16_t blocks = s.u16();
    const uint16_t cur    = s.u16();
    const bool playing    = s.u8() != 0;
    const bool resumable  = s.u8() != 0;
    if (!s.ok) return false;
    if (type == TAPE_FTYPE_EMPTY) return true;   // there was no tape: nothing to place
    if (type != tapeFileType || size != (uint32_t)tapeFileSize || blocks != (uint16_t)tapeNumBlocks)
        return false;

    // Quietly out of whatever this session's tape was doing (Stop() would toast).
    s_held = false;
    tapeStatus = TAPE_STOPPED;
    tapePhase = TAPE_PHASE_STOPPED;
    tapeEarBit = 0;
    tapeAutoPlay = false;
    pzxFlashCont = false;
    FreeSymDefTable();
    if (cswBlock.obj.fs) f_close(&cswBlock);
    tapeCurBlock = cur < tapeNumBlocks ? cur : 0;
    if (!playing) return true;
    if (!resumable) { Play(); return true; }

    const uint32_t pos = s.u32();
    const uint64_t elapsed = s.u64();
    const uint8_t phase = s.u8();
    const uint8_t ear = s.u8(), curByte = s.u8(), bitMask = s.u8(), lastBits = s.u8(), endMask = s.u8();
    const uint16_t hdrPulses = s.u16();
    const uint32_t next = s.u32(), blockLen = s.u32(), bbc = s.u32(), playOff = s.u32(), pause = s.u32();
    uint16_t t[9];
    for (int i = 0; i < 9; i++) t[i] = s.u16();
    const uint16_t loops = s.u16(), lstart = s.u16();
    const uint32_t lbl = s.u32(), lbbc = s.u32();
    const bool lfirst = s.u8() != 0;
    const uint16_t cseq = s.u16();
    const uint32_t cblk = s.u32();
    const uint16_t prep = s.u16();
    const uint32_t pdur = s.u32(), pbend = s.u32();
    uint16_t s0[PZX_MAX_PULSES], s1[PZX_MAX_PULSES];
    for (int i = 0; i < PZX_MAX_PULSES; i++) s0[i] = s.u16();
    for (int i = 0; i < PZX_MAX_PULSES; i++) s1[i] = s.u16();
    const uint8_t p0 = s.u8(), p1 = s.u8(), csp = s.u8();
    const uint32_t pbits = s.u32();
    const uint16_t ptail = s.u16();
    const uint32_t pdend = s.u32();
    if (!s.ok || pos > size || !tapePhaseResumable(phase) || p0 > PZX_MAX_PULSES || p1 > PZX_MAX_PULSES ||
        f_lseek(&tape, pos) != FR_OK) {
        Play();   // the block from its pilot is still better than nothing
        return true;
    }
    tapePhase = phase; tapeEarBit = ear; tapeCurByte = curByte; tapeBitMask = bitMask;
    tapeLastByteUsedBits = lastBits; tapeEndBitMask = endMask;
    tapeHdrPulses = hdrPulses; tapeNext = next; tapeBlockLen = blockLen; tapebufByteCount = bbc;
    tapePlayOffset = playOff; tapeBlkPauseLen = pause;
    tapeSyncLen = t[0]; tapeSync1Len = t[1]; tapeSync2Len = t[2];
    tapeBit0PulseLen = t[3]; tapeBit1PulseLen = t[4];
    tapeBit0PulseLen2 = t[5]; tapeBit1PulseLen2 = t[6];
    tapeHdrLong = t[7]; tapeHdrShort = t[8];
    nLoops = loops; loopStart = lstart; loop_tapeBlockLen = lbl; loop_tapebufByteCount = lbbc;
    loop_first = lfirst; callSeq = cseq; callBlock = (int)cblk;
    pzxPulseRep = prep; pzxPulseDur = pdur; pzxPulseBlockEnd = pbend;
    memcpy(pzxS0, s0, sizeof(s0)); memcpy(pzxS1, s1, sizeof(s1));
    pzxP0 = p0; pzxP1 = p1; pzxCurSymPulse = csp;
    pzxBitCount = pbits; pzxTailLen = ptail; pzxDataBlockEnd = pdend;
    GetBlock = tapeFileType == TAPE_FTYPE_TZX ? &TZX_GetBlock
             : tapeFileType == TAPE_FTYPE_PZX ? &PZX_GetBlock : &TAP_GetBlock;
    GDBEnd = false;
    tapeStatus = TAPE_LOADING;
    const uint64_t now = tapeClock();
    tapeStart = now - elapsed;   // may wrap: Read() takes now - tapeStart
    wearReset();
    if (VIDEO::OSD) VIDEO::OSD = 1;
    return true;
}

uint64_t Tape::clockNow() { return tapeClock(); }

IRAM_ATTR void Tape::Read() {
#if PICOSPECCY_WIFI
    if (btLive) { tapeEarBit = BT_Level(tapeClock()); return; }   // Tape_BT.cpp
#endif
#ifdef LOAD_WAV_PIO
    if ( tapeFileType == TAPE_FTYPE_EMPTY && Config::real_player ) {
        tapeEarBit = pcm_data_in();
        return;
    }
#endif
    uint64_t tapeCurrent = tapeClock() - tapeStart; // states since start
    FIL* tape = &Tape::tape;
    if ( tapeFileType == TAPE_FTYPE_MP3 ) {
        if (!mf) return;
        uint32_t FPS = 50;
        uint32_t samplesPerFrame = musicFileGetSampleRate(mf) / FPS; // samples/second / frame/second; ~44100 / 50 = 882
        uint32_t statesPerSample = tapeFrameT() / samplesPerFrame; // states/frame / samples/frame; ~70000 / 882 = 79
        FSIZE_t sampleNumber = sampleNumber = tapeCurrent * (musicFileIsStereo(mf) ? 2 : 1) / statesPerSample;
        // + wav_offset; // states / states/sample
        size_t t = mp3_read;
        if (sampleNumber < mp3_read) {
            int16_t v = d_buff[sampleNumber];
            tapeEarBit = v > 0 ? 1 : 0;
//                    tapePlayOffset = sampleNumber;
        } else if (!musicFileRead(mf, d_buff, RAM_BUFFER_LENGTH, &mp3_read)) {
            Stop();
            musicFileClose(mf);
        } else {
            tapePlayOffset = mf->file_offset;
            sampleNumber -= t;
            if (sampleNumber < mp3_read) {
                int16_t v = d_buff[sampleNumber];
                tapeEarBit = v > 0 ? 1 : 0;
            }
        }
        wearAudio();
        tapeStart = tapeClock() - tapeCurrent; // recover?
        return;
    }
    else if ( tapeFileType == TAPE_FTYPE_WAV ) {
        uint32_t FPS = 50; /// VIDEO::framecnt / (ESPectrum::totalseconds / 1000000); // ~50 fps
        uint32_t samplesPerFrame = wav.freq / FPS; // samples/second / frame/second; ~44100 / 50 = 882
        uint32_t statesPerSample = tapeFrameT() / samplesPerFrame; // states/frame / samples/frame; ~70000 / 882 = 79
        FSIZE_t sampleNumber;
        if (wav.ch == 1) { // mono
            if (wav.byte_per_sample == 1) { // 8-bit
                sampleNumber = tapeCurrent / statesPerSample + wav_offset; // states / states/sample
            } else { // 2 bytes per sample
                sampleNumber = tapeCurrent * 2 / statesPerSample + wav_offset + 1; // states / states/sample
            }
        } else { // 2 channels
            if (wav.byte_per_sample == 2) { // 8-bit per channel
                sampleNumber = tapeCurrent * 2 / statesPerSample + wav_offset; // states / states/sample
            } else  { // 16-bit
                sampleNumber = tapeCurrent * 4 / statesPerSample + wav_offset + 1; // states / states/sample
            }
        }
        if (tapeFileSize >= sampleNumber) {
            f_lseek(tape, sampleNumber);
            // 8-bit WAV samples are UNSIGNED (centre 0x80): the low half is one level,
            // the high half the other. The old `(int8_t)v > 0` put 0x00 with the HIGH
            // half, so a saturated 0x00/0xFF square wave never toggled (a generated
            // Enterprise tape). Same polarity as before for every other value.
            const uint8_t v = (uint8_t)readByteFile(tape);
            tapeEarBit = v < 0x80 ? 1 : 0;
            tapePlayOffset = sampleNumber;
        } else {
            Stop();
            wavElapsed = 0;                   // the end: Play() starts over
            f_lseek(tape, 0);
        }
        wearAudio();
        tapeStart = tapeClock() - tapeCurrent; // recover?
        return;
    }
    if (tapeCurrent >= tapeNext) {
        do {
            tapeCurrent -= tapeNext;
            switch (tapePhase) {
            case TAPE_PHASE_CSWF:
                CSW_Step();          // flash: one call per pulse
                break;
            case TAPE_PHASE_EPTEF:
                EPTE_Step();
                break;
            case TAPE_PHASE_CSW:
                tapeEarBit ^= 1;
                if (CSW_CompressionType == 1) { // RLE
                    CSW_PulseLenght = readByteFile(tape);
                    tapebufByteCount++;                
                    if (tapebufByteCount == tapeBlockLen) {
                        tapeCurByte = CSW_PulseLenght;
                        if (tapeBlkPauseLen == 0) {
                            tapeCurBlock++;
                            GetBlock();
                        } else {
                            tapePhase = TAPE_PHASE_TAIL;
                            tapeNext  = TAPE_PHASE_TAIL_LEN;
                        }
                        break;
                    }
                    if (CSW_PulseLenght == 0) {
                        CSW_PulseLenght = readByteFile(tape) | (readByteFile(tape) << 8) | (readByteFile(tape) << 16) | (readByteFile(tape) << 24);
                        tapebufByteCount += 4;
                    }                
                    tapeNext = CSW_SampleRate * CSW_PulseLenght;
                } else { // Z-RLE
                    CSW_PulseLenght = readByteFile(&cswBlock);
                    if (f_eof(&cswBlock)) {
                        f_close(&cswBlock);
                        tapeCurByte = readByteFile(tape);
                        if (tapeBlkPauseLen == 0) {
                            tapeCurBlock++;
                            GetBlock();
                        } else {
                            tapePhase = TAPE_PHASE_TAIL;
                            tapeNext  = TAPE_PHASE_TAIL_LEN;
                        }
                        break;
                    }
                    if (CSW_PulseLenght == 0) {
                        CSW_PulseLenght = readByteFile(&cswBlock) | (readByteFile(&cswBlock) << 8)
                                      | (readByteFile(&cswBlock) << 16) | (readByteFile(&cswBlock) << 24);
                    }                
                    tapeNext = CSW_SampleRate * CSW_PulseLenght;
                }
                break;
            case TAPE_PHASE_GDB_PILOTSYNC:

                // Get next pulse lenght from current symbol
                if (++curGDBPulse < npp)
                    tapeNext = SymDefTable[GDBsymbol].PulseLenghts[curGDBPulse];

                if (tapeNext == 0 || curGDBPulse == npp) {

                    // printf("curGDBPulse: %d, npp: %d\n",(int)curGDBPulse,(int)npp);

                    // Next repetition
                    if (--tapeHdrPulses == 0) {
                        
                        // Get next symbol in PRLE
                        curGDBSymbol++;

                        if (curGDBSymbol < totp) { // If not end of PRLE

                            // Read pulse data
                            GDBsymbol = readByteFile(tape); // Read Symbol to be represented from PRLE

                            // Get symbol flags
                            switch (SymDefTable[GDBsymbol].SymbolFlags) {
                                case 0:
                                    tapeEarBit ^= 1;
                                    break;
                                case 1:
                                    break;                                    
                                case 2:
                                    tapeEarBit = 0;
                                    break;
                                case 3:
                                    tapeEarBit = 1;
                                    break;
                            }

                            // Get first pulse lenght from array of pulse lenghts
                            tapeNext = SymDefTable[GDBsymbol].PulseLenghts[0];

                            // Get number of repetitions from PRLE[0]
                            tapeHdrPulses = readByteFile(tape) | (readByteFile(tape) << 8); // Number of repetitions of symbol
                            
                            curGDBPulse = 0;

                            tapebufByteCount += 3;

                        } else {
                            
                            // End of PRLE

                            // Free SymDefTable
                            FreeSymDefTable();

                            // End of pilotsync. Is there data stream ?
                            if (totd > 0) {

                                // printf("\nPULSES (DATA)\n");

                                // Allocate memory for the array of pointers to struct Symdef
                                SymDefTable = new Symdef[asd];
                                SymDefTableSize = asd;

                                // Allocate memory for each row
                                for (int i = 0; i < asd; i++) {
                                    // Initialize each element in the row
                                    SymDefTable[i].SymbolFlags = readByteFile(tape);
                                    tapebufByteCount += 1;
                                    SymDefTable[i].PulseLenghts = new uint16_t[npd];
                                    for(int j = 0; j < npd; j++) {
                                        SymDefTable[i].PulseLenghts[j] = readByteFile(tape) | (readByteFile(tape) << 8);
                                        tapebufByteCount += 2;
                                    }

                                }

                                // printf("-----------------------\n");
                                // printf("Data Sync Symbol Table\n");
                                // printf("Asd: %d, Npd: %d\n",asd,npd);
                                // printf("-----------------------\n");
                                // for (int i = 0; i < asd; i++) {
                                //     printf("%d: %d; ",i,(int)SymDefTable[i].SymbolFlags);
                                //     for (int j = 0; j < npd; j++) {
                                //         printf("%d,",(int)SymDefTable[i].PulseLenghts[j]);
                                //     }
                                //     printf("\n");
                                // }
                                // printf("-----------------------\n");

                                // printf("END DATA SYMBOL TABLE GDB -> tapeCurByte: %d, Tape pos: %d, Tapebbc: %d\n", tapeCurByte,(int)(ftell(tape)),tapebufByteCount);

                                curGDBSymbol = 0;
                                curGDBPulse = 0;
                                curBit = 7;

                                // Read data stream first symbol
                                GDBsymbol = 0;

                                tapeCurByte = readByteFile(tape);
                                tapebufByteCount += 1;

                                // printf("tapeCurByte: %d, nb:%d\n", (int)tapeCurByte,(int)nb);

                                for (int i = nb; i > 0; i--) {
                                    GDBsymbol <<= 1;
                                    GDBsymbol |= ((tapeCurByte >> (curBit)) & 0x01);
                                    if (curBit == 0) {
                                        tapeCurByte = readByteFile(tape);
                                        tapebufByteCount += 1;
                                        curBit = 7;
                                    } else
                                        curBit--;
                                }
                                
                                // Get symbol flags
                                switch (SymDefTable[GDBsymbol].SymbolFlags) {
                                case 0:
                                    tapeEarBit ^= 1;
                                    break;
                                case 1:
                                    break;                                    
                                case 2:
                                    tapeEarBit = 0;
                                    break;
                                case 3:
                                    tapeEarBit = 1;
                                    break;
                                }

                                // Get first pulse lenght from array of pulse lenghts
                                tapeNext = SymDefTable[GDBsymbol].PulseLenghts[0];

                                tapePhase = TAPE_PHASE_GDB_DATA;

                                // printf("Curbit: %d, GDBSymbol: %d, Flags: %d, tapeNext: %d\n",(int)curBit,(int)GDBsymbol,(int)(SymDefTable[GDBsymbol].SymbolFlags & 0x3),(int)tapeNext);

                            } else {

                                tapeCurByte = readByteFile(tape);
                                tapeEarBit ^= 1;
                                tapePhase=TAPE_PHASE_TAIL_GDB;
                                tapeNext = TAPE_PHASE_TAIL_LEN_GDB;

                            }

                        }

                    } else {

                        // Modify tapeearbit according to symbol flags
                        switch (SymDefTable[GDBsymbol].SymbolFlags) {
                            case 0:
                                tapeEarBit ^= 1;
                                break;
                            case 1:
                                break;                                    
                            case 2:
                                tapeEarBit = 0;
                                break;
                            case 3:
                                tapeEarBit = 1;
                                break;
                        }

                        tapeNext = SymDefTable[GDBsymbol].PulseLenghts[0];

                        curGDBPulse = 0;

                    }

                } else {

                    tapeEarBit ^= 1;

                }

                break;
            
            case TAPE_PHASE_GDB_DATA:

                // Get next pulse lenght from current symbol
                if (++curGDBPulse < npd)
                    tapeNext = SymDefTable[GDBsymbol].PulseLenghts[curGDBPulse];

                if (curGDBPulse == npd || tapeNext == 0) {

                    // Get next symbol in data stream
                    curGDBSymbol++;

                    if (curGDBSymbol < totd) { // If not end of data stream

                        // Read data stream next symbol
                        GDBsymbol = 0;

                        // printf("tapeCurByte: %d, NB: %d, ", tapeCurByte,nb);

                        for (int i = nb; i > 0; i--) {
                            GDBsymbol <<= 1;
                            GDBsymbol |= ((tapeCurByte >> (curBit)) & 0x01);
                            if (curBit == 0) {
                                tapeCurByte = readByteFile(tape);
                                tapebufByteCount += 1;
                                curBit = 7;
                            } else
                                curBit--;
                        }

                        // Get symbol flags
                        switch (SymDefTable[GDBsymbol].SymbolFlags) {
                            case 0:
                                tapeEarBit ^= 1;
                                break;
                            case 1:
                                break;                                    
                            case 2:
                                tapeEarBit = 0;
                                break;
                            case 3:
                                tapeEarBit = 1;
                                break;
                        }

                        // Get first pulse lenght from array of pulse lenghts
                        tapeNext = SymDefTable[GDBsymbol].PulseLenghts[0];

                        curGDBPulse = 0;

                    } else {

                        // Needed Adjustment
                        tapebufByteCount--;

                        // printf("END DATA GDB -> tapeCurByte: %d, Tape pos: %d, Tapebbc: %d, TapeBlockLen: %d\n", tapeCurByte,(int)(ftell(tape)),tapebufByteCount, tapeBlockLen);
                        
                        // Free SymDefTable
                        FreeSymDefTable();

                        if (tapeBlkPauseLen == 0) {
                            if (tapeCurByte == 0x13) tapeEarBit ^= 1; // This is needed for Basil, maybe for others (next block == Pulse sequence)
                            // if (tapeCurByte != 0x19) tapeEarBit ^= 1; // This is needed for Basil, maybe for others (next block != GDB)

                            GDBEnd = true; // Provisional: add special end to GDB data blocks with pause 0

                            tapeCurBlock++;
                            GetBlock();

                        } else {

                            GDBEnd = false; // Provisional: add special end to GDB data blocks with pause 0

                            tapeEarBit ^= 1;
                            tapePhase=TAPE_PHASE_TAIL_GDB;
                            tapeNext = TAPE_PHASE_TAIL_LEN_GDB;

                        }

                    }
                } else {
                    tapeEarBit ^= 1;
                }
                break;

            case TAPE_PHASE_TAIL_GDB:
                tapeEarBit = 0;
                tapePhase=TAPE_PHASE_PAUSE_GDB;
                tapeNext=tapeBlkPauseLen;
                break;

            case TAPE_PHASE_PAUSE_GDB:
                tapeEarBit = 1;
                tapeCurBlock++;
                GetBlock();
                break;

            case TAPE_PHASE_DRB:
                tapeBitMask = (tapeBitMask >> 1) | (tapeBitMask << 7);
                if (tapeBitMask == tapeEndBitMask) {
                    tapeCurByte = readByteFile(tape);
                    tapebufByteCount++;
                    if (tapebufByteCount == tapeBlockLen) {
                        if (tapeBlkPauseLen == 0) {
                            tapeCurBlock++;
                            GetBlock();
                        } else {
                            tapePhase=TAPE_PHASE_TAIL;
                            tapeNext = TAPE_PHASE_TAIL_LEN;
                        }
                        break;
                    } else if ((tapebufByteCount + 1) == tapeBlockLen) {
                        if (tapeLastByteUsedBits < 8 )
                            tapeEndBitMask >>= tapeLastByteUsedBits;
                        else
                            tapeEndBitMask = 0x80;                        
                    } else {
                        tapeEndBitMask = 0x80;
                    }
                    tapeEarBit = tapeCurByte & tapeBitMask ? 1 : 0;
                } else {
                    tapeEarBit = tapeCurByte & tapeBitMask ? 1 : 0;
                }
                break;
            case TAPE_PHASE_SYNC:
                tapeEarBit ^= 1;
                if (--tapeHdrPulses == 0) {
                    tapePhase=TAPE_PHASE_SYNC1;
                    tapeNext=tapeSync1Len;
                }
                break;
            case TAPE_PHASE_SYNC1:
                tapeEarBit ^= 1;
                tapePhase=TAPE_PHASE_SYNC2;
                tapeNext=tapeSync2Len;
                break;
            case TAPE_PHASE_SYNC2:
                if (tapebufByteCount == tapeBlockLen) { // This is for blocks with data lenght == 0
                    if (tapeBlkPauseLen == 0) {
                        tapeCurBlock++;
                        GetBlock();
                    } else {
                        tapePhase=TAPE_PHASE_TAIL;
                        tapeNext=TAPE_PHASE_TAIL_LEN;                        
                    }
                    break;
                }
                tapeEarBit ^= 1;
                tapePhase=TAPE_PHASE_DATA1;
                tapeNext = tapeCurByte & tapeBitMask ? tapeBit1PulseLen : tapeBit0PulseLen;
                break;
            case TAPE_PHASE_DATA1:
                tapeEarBit ^= 1;
                tapePhase=TAPE_PHASE_DATA2;
                tapeNext = tapeCurByte & tapeBitMask ? tapeBit1PulseLen2 : tapeBit0PulseLen2;
                break;
            case TAPE_PHASE_DATA2:
                tapeEarBit ^= 1;
                tapeBitMask = tapeBitMask >>1 | tapeBitMask <<7;
                if (tapeBitMask == tapeEndBitMask) {
                    tapeCurByte = readByteFile(tape);                    
                    tapebufByteCount++;
                    if (tapebufByteCount == tapeBlockLen) {
                        if (tapeBlkPauseLen == 0) {
                            if (tapeFileType == TAPE_FTYPE_PZX && pzxTailLen > 0) {
                                tapePhase = TAPE_PHASE_TAIL;
                                tapeNext = pzxTailLen;
                            } else {
                                tapeCurBlock++;
                                GetBlock();
                            }
                        } else {
                            tapePhase=TAPE_PHASE_TAIL;
                            tapeNext=TAPE_PHASE_TAIL_LEN;
                        }
                        break;
                    } else if ((tapebufByteCount + 1) == tapeBlockLen) {
                        if (tapeLastByteUsedBits < 8 )
                            tapeEndBitMask >>= tapeLastByteUsedBits;
                        else
                            tapeEndBitMask = 0x80;                        
                    } else {
                        tapeEndBitMask = 0x80;
                    }
                }
                tapePhase=TAPE_PHASE_DATA1;
                tapeNext = tapeCurByte & tapeBitMask ? tapeBit1PulseLen : tapeBit0PulseLen;
                break;
            case TAPE_PHASE_PURETONE:
                tapeEarBit ^= 1;
                if (--tapeHdrPulses == 0) {
                    tapeCurByte = readByteFile(tape);
                    tapeCurBlock++;
                    GetBlock();
                }
                break;
            case TAPE_PHASE_PULSESEQ:
                tapeEarBit ^= 1;
                if (--tapeHdrPulses == 0) {
                    tapeCurByte = readByteFile(tape);
                    tapeCurBlock++;
                    GetBlock();
                } else {
                    tapeNext=(readByteFile(tape) | (readByteFile(tape) << 8));
                    tapebufByteCount += 2;
                }
                break;
            case TAPE_PHASE_PZX_PULS:
                tapeEarBit ^= 1;
                pzxPulseRep--;
                // Read next pulse entry when current one exhausted
                while (pzxPulseRep == 0) {
                    if ((uint32_t)f_tell(tape) >= pzxPulseBlockEnd) {
                        // End of PULS block
                        tapeCurBlock++;
                        GetBlock();
                        goto pzx_puls_done;
                    }
                    // Decode next PULS entry
                    uint16_t w;
                    pzxPulseRep = 1;
                    w = readByteFile(tape) | (readByteFile(tape) << 8);
                    if (w > 0x8000) {
                        pzxPulseRep = w & 0x7FFF;
                        w = readByteFile(tape) | (readByteFile(tape) << 8);
                    }
                    if (w >= 0x8000) {
                        pzxPulseDur = ((uint32_t)(w & 0x7FFF) << 16) | (readByteFile(tape) | (readByteFile(tape) << 8));
                    } else {
                        pzxPulseDur = w;
                    }
                    if (pzxPulseDur == 0) {
                        // Zero-duration: toggle for odd count, consume entry
                        if (pzxPulseRep & 1) tapeEarBit ^= 1;
                        pzxPulseRep = 0; // loop will read next entry
                        continue;
                    }
                }
                tapeNext = pzxPulseDur;
                pzx_puls_done:
                break;

            case TAPE_PHASE_PZX_DATA: {
                // Multi-pulse symbol playback for PZX DATA blocks
                tapeEarBit ^= 1;
                uint16_t* seq;
                uint8_t pN;
                // Determine which symbol we're in based on current bit
                if (tapeCurByte & tapeBitMask) {
                    seq = pzxS1; pN = pzxP1;
                } else {
                    seq = pzxS0; pN = pzxP0;
                }
                pzxCurSymPulse++;
                if (pzxCurSymPulse < pN) {
                    tapeNext = seq[pzxCurSymPulse];
                } else {
                    // Symbol complete, advance to next bit
                    pzxBitCount--;
                    if (pzxBitCount == 0) {
                        // All bits done, output tail pulse
                        if (pzxTailLen == 0) {
                            tapeCurBlock++;
                            GetBlock();
                        } else {
                            tapeEarBit ^= 1;
                            tapePhase = TAPE_PHASE_TAIL;
                            tapeBlkPauseLen = 0;
                            tapeNext = pzxTailLen;
                        }
                        break;
                    }
                    // Next bit
                    tapeBitMask >>= 1;
                    if (tapeBitMask == 0) {
                        tapeBitMask = 0x80;
                        tapeCurByte = readByteFile(tape);
                    }
                    // Start new symbol
                    if (tapeCurByte & tapeBitMask) {
                        seq = pzxS1; pN = pzxP1;
                    } else {
                        seq = pzxS0; pN = pzxP0;
                    }
                    pzxCurSymPulse = 0;
                    tapeNext = seq[0];
                }
                break;
            }

            case TAPE_PHASE_END:
                tapeEarBit = 1;
                tapeCurBlock = 0;
                Stop();
                f_lseek(tape, 0);
                tapeNext = 0xFFFFFFFF;
                break;
            case TAPE_PHASE_TAIL:
                tapeEarBit = 0;
                tapePhase=TAPE_PHASE_PAUSE;
                tapeNext=tapeBlkPauseLen;
                break;
            case TAPE_PHASE_PAUSE:
                // TAP: the pause level runs on into the pilot (see Play).
                tapeEarBit = (tapeFileType == TAPE_FTYPE_TAP) ? 0 : 1;
                tapeCurBlock++;
                GetBlock();
            } 
            tapeNext = wearPulse(tapeNext);
        } while (tapeCurrent >= tapeNext);

        // More precision just for DRB and CSW. Makes some loaders work but bigger TAIL_LEN also does and seems better solution.
        // if (tapePhase == TAPE_PHASE_DRB || tapePhase == TAPE_PHASE_CSW)
            tapeStart = tapeClock() - tapeCurrent;
        // else
        //     tapeStart = tapeClock();

    }
}

// The SA-BYTES trap (Z80_JLS.cpp, PC 0x04D4): one block, A = flag, IX = start, DE = length,
// appended to SAVE_PATH. A file of its own, never the tape in the deck: SAVE must not grow
// a user's game image. (Until 2026-12-20 every block went to a file called "none" with
// FA_CREATE_ALWAYS, so only the last one survived.) False = nothing written, registers intact.
static const char SAVE_PATH[] = "/saved.tap";

bool Tape::Save() {
    if (!FileUtils::fsMount) return false;
    FIL* f = fopen2(SAVE_PATH, FA_WRITE | FA_OPEN_APPEND);
    if (!f) {
        OSD::notify(OSD_TAPE_SAVE_ERR, LEVEL_WARN);
        return false;
    }
    const uint8_t flag = Z80::getRegA();
    uint16_t ix = Z80::getRegIX(), de = Z80::getRegDE();
    const FSIZE_t start = f_size(f);
    const uint16_t len = (uint16_t)(de + 2);
    uint8_t buf[64];
    uint32_t n = 0;
    uint8_t x = flag;
    bool ok = true;
    auto put = [&](uint8_t b) {
        buf[n++] = b;
        if (n == sizeof(buf)) { UINT bw; ok = ok && f_write(f, buf, n, &bw) == FR_OK && bw == n; n = 0; }
    };
    put((uint8_t)len); put((uint8_t)(len >> 8)); put(flag);
    for (uint32_t i = de; i; i--) {
        const uint8_t b = MemESP::readbyte(ix++);
        x ^= b;
        put(b);
    }
    put(x);
    if (n) { UINT bw; ok = ok && f_write(f, buf, n, &bw) == FR_OK && bw == n; }
    if (!ok) { f_lseek(f, start); f_truncate(f); }     // a full card: no torn block
    fclose2(f);
    if (!ok) { OSD::notify(OSD_TAPE_SAVE_ERR, LEVEL_WARN); return false; }
    if (flag == 0) OSD::notify(OSD_TAPE_SAVED, LEVEL_INFO);
    Z80::setRegIX((uint16_t)(ix + 1));
    Z80::setRegDE(0);
    return true;
}

// The ROM trap found nothing it can fill from the file: the ROM is inside LD-BYTES
// and will wait on the tape signal, so the tape has to RUN. Started only when it is
// stopped — a tape already playing in real time is exactly what the ROM needs, and
// Play() would restart the block under it. Play() seeks to tapeCurBlock itself.
static void flashPlayFallback() {
    if (Tape::tapeStatus != TAPE_LOADING) Tape::Play();
}

// ── Block-level access for a machine's own trap (Sam::tapeTrap) ───────────────
// The TAP / TZX locating of FlashLoad below, without its Spectrum register
// conventions. PZX/CSW/WAV: nothing block-shaped to hand out — play for real.
bool Tape::flashBlockOpen(FlashBlk& b) {
    b.flag = 0; b.dataLen = 0;
    if (tapeFileName == "none") return false;
    if (tapeFileType != TAPE_FTYPE_TAP && tapeFileType != TAPE_FTYPE_TZX) {
        flashPlayFallback();
        return false;
    }
    // A trap while the tape PLAYS: the block's trailing pause has not ended, so
    // tapeCurBlock still names the block the ROM just read (see FlashLoad).
    if (tapeStatus == TAPE_LOADING &&
        (tapePhase == TAPE_PHASE_TAIL || tapePhase == TAPE_PHASE_PAUSE)) {
        if (tapeCurBlock < tapeNumBlocks - 1) tapeCurBlock++;
        else return false;
    }
    FIL* t = &Tape::tape;
    if (tapeFileType == TAPE_FTYPE_TZX) {
        const int savedBlock = tapeCurBlock;
        uint8_t id = 0;
        while (tapeCurBlock < tapeNumBlocks) {
            CalcTZXBlockPos(tapeCurBlock);
            id = readByteFile(t);
            if (id == 0x10 || id == 0x11 || id == 0x14) break;
            tapeCurBlock++;
        }
        if (tapeCurBlock >= tapeNumBlocks) {
            tapeCurBlock = savedBlock;
            flashPlayFallback();
            return false;
        }
        CalcTZXBlockPos(tapeCurBlock);
        id = readByteFile(t);
        uint32_t len;
        if (id == 0x10) {                       // pause(2) len(2)
            readByteFile(t); readByteFile(t);
            len = readByteFile(t) | (readByteFile(t) << 8);
        } else if (id == 0x11) {                // pilot sync1 sync2 bit0 bit1 pilotlen (12) lastbits pause(2) len(3)
            for (int i = 0; i < 15; i++) readByteFile(t);
            len = readByteFile(t) | (readByteFile(t) << 8) | ((uint32_t)readByteFile(t) << 16);
        } else {                                // 0x14: bit0 bit1 (4) lastbits pause(2) len(3)
            for (int i = 0; i < 7; i++) readByteFile(t);
            len = readByteFile(t) | (readByteFile(t) << 8) | ((uint32_t)readByteFile(t) << 16);
        }
        if (len == 0) { flashBlockDone(); return tapeCurBlock ? flashBlockOpen(b) : false; }
        b.flag = readByteFile(t);
        b.dataLen = len - 1;
        return true;
    }
    if (!tape.obj.fs) {
        string fname = FileUtils::TAP_Path + tapeFileName;
        if (f_open(&tape, fname.c_str(), FA_READ) != FR_OK) return false;
    }
    CalcTapBlockPos(tapeCurBlock);
    const uint32_t len = readByteFile(t) | (readByteFile(t) << 8);
    if (len == 0) { flashBlockDone(); return tapeCurBlock ? flashBlockOpen(b) : false; }
    b.flag = readByteFile(t);
    b.dataLen = len - 1;
    return true;
}

uint8_t Tape::flashBlockRead() { return readByteFile(&Tape::tape); }

void Tape::flashBlockDone() {
    if (tapeCurBlock < tapeNumBlocks - 1) tapeCurBlock++;
    else { tapeCurBlock = 0; f_lseek(&Tape::tape, 0); }
}

bool Tape::FlashLoad() {
    if (Z80Ops::isALF) { // unsupported now
        return false;
    }
    tapFlashCont = false;
    // The rest of a block TAP_ContinueFrom left playing is not what the ROM is
    // asking for now, wherever the deck is inside it.
    if (tapeStatus == TAPE_LOADING &&
        (tapeFileType == TAPE_FTYPE_TAP || tapeFileType == TAPE_FTYPE_PZX) &&
        s_tapContBlock >= 0 && tapeCurBlock == s_tapContBlock) {
        s_tapContBlock = -1;
        if (tapeCurBlock < tapeNumBlocks - 1) tapeCurBlock++;
        else return false;
        tapeStatus = TAPE_STOPPED;
        tapePhase = TAPE_PHASE_STOPPED;
    }

    // The trap may fire while the tape is PLAYING in real time: a .pss saved mid-load
    // with Fast load off and restored with it on, or Fast load switched on mid-load.
    // The pulse machine advances tapeCurBlock only when a block's trailing pause ENDS
    // (Read(), TAPE_PHASE_PAUSE), and the ROM re-enters LD-BYTES for the next block
    // well inside that pause — so here tapeCurBlock still names the block the ROM has
    // just read, and loading it again feeds a header to a data request (flag mismatch,
    // the whole tape then runs one block out of step). The block is finished: start
    // from the next one. Mid-block phases keep the current block — the ROM has missed
    // its start, and the file still has all of it.
    if (tapeStatus == TAPE_LOADING &&
        (tapeFileType == TAPE_FTYPE_TAP || tapeFileType == TAPE_FTYPE_TZX) &&
        (tapePhase == TAPE_PHASE_TAIL || tapePhase == TAPE_PHASE_PAUSE)) {
        if (tapeCurBlock < tapeNumBlocks - 1) tapeCurBlock++;
        else return false;          // that was the last block: nothing left to load
    }

    if (tapeFileType == TAPE_FTYPE_TZX) {
        // TZX flash load: supported for 0x10 (Standard) and 0x14 (Pure Data) blocks.
        // Skip metadata/non-data blocks (archive info, text, group markers, pure tone,
        // pulse sequence, etc.) to find the next loadable block.
        FIL* tape = &Tape::tape;
        const int savedBlock = tapeCurBlock;
        uint8_t foundId = 0;
        while (tapeCurBlock < tapeNumBlocks) {
            CalcTZXBlockPos(tapeCurBlock);
            foundId = readByteFile(tape);
            if (foundId == 0x10 || foundId == 0x14) break;
            tapeCurBlock++;
        }
        if (tapeCurBlock >= tapeNumBlocks) {
            // Nothing flash-loadable from here on (turbo, direct recording, raw
            // pulses): the ROM is in LD-BYTES and only the real tape can feed it.
            tapeCurBlock = savedBlock;
            flashPlayFallback();
            return false;
        }
        // Re-seek to block start to read header cleanly
        CalcTZXBlockPos(tapeCurBlock);
        foundId = readByteFile(tape);
        uint16_t blockLen;
        if (foundId == 0x10) {
            // Standard Speed Data: pause(2) + len(2) + flag(1) + data
            readByteFile(tape); readByteFile(tape); // pause
            blockLen = (readByteFile(tape) | (readByteFile(tape) << 8));
        } else {
            // Pure Data (0x14): b0(2)+b1(2)+lastbits(1)+pause(2)+len(3) + flag(1) + data
            readByteFile(tape); readByteFile(tape); // b0
            readByteFile(tape); readByteFile(tape); // b1
            readByteFile(tape);                     // lastbits
            readByteFile(tape); readByteFile(tape); // pause
            blockLen = (readByteFile(tape) | (readByteFile(tape) << 8));
            readByteFile(tape);                     // 3rd byte of 24-bit len (ignored)
        }
        uint8_t tapeFlag = readByteFile(tape);

        if (Z80::getRegAx() != tapeFlag) {
            Z80::setFlags(0x00);
            Z80::setRegA(Z80::getRegAx() ^ tapeFlag);
            if (tapeCurBlock < (tapeNumBlocks - 1)) {
                tapeCurBlock++;
                CalcTZXBlockPos(tapeCurBlock);
            } else {
                tapeCurBlock = 0;
                f_lseek(tape, 0);
            }
            return true;
        }

        Z80::setRegA(tapeFlag);

        int count = 0;
        int addr = Z80::getRegIX();
        int nBytes = Z80::getRegDE();
        int addr2 = addr & 0x1fff;
        uint8_t page = addr >> 13;

        if ((addr2 + nBytes) <= 0x2000) {
            UINT br;
            MemESP::ensureResident(page); // accessor bank → real frame before raw f_read
            uint8_t* p = MemESP::ramCurrent[page];
            // A request longer than the block (HGFXHAM8 asks #5000 for 193 bytes)
            // stores only what the tape has: data + the parity byte.
            const int rd = nBytes > (blockLen - 1) ? (blockLen - 1) : nBytes;
            if ( p < (uint8_t*)0x11000000 || (page <= 1 && !MemESP::page0ram) ) {
                f_lseek(tape, f_tell(tape) + rd);
            } else {
                MemESP::ensureResident(page);
                    mem_desc_t::mark_bank_dirty(page); // direct write past writebyte
                f_read(tape, &p[addr2], rd, &br);
            }
            while ((count < nBytes) && (count < blockLen - 1)) {
                Z80::Xor(MemESP::readbyte(addr));
                addr = (addr + 1) & 0xffff;
                count++;
            }
        } else {
            int chunk1 = 0x2000 - addr2;
            int chunkrest = nBytes > (blockLen - 1) ? (blockLen - 1) : nBytes;
            do {
                if (chunk1 > chunkrest) chunk1 = chunkrest;   // short block inside the first page
                if ((page > 1) && (page < 8)) {
                    UINT br;
                    MemESP::ensureResident(page);
                    mem_desc_t::mark_bank_dirty(page); // direct write past writebyte
                    f_read(tape, &MemESP::ramCurrent[page][addr2], chunk1, &br);
                    for (int i=0; i < chunk1; i++) {
                        Z80::Xor(MemESP::readbyte(addr));
                        addr = (addr + 1) & 0xffff;
                        count++;
                    }
                } else {
                    for (int i=0; i < chunk1; i++) {
                        Z80::Xor(readByteFile(tape));
                        addr = (addr + 1) & 0xffff;
                        count++;
                    }
                }
                addr2 = 0;
                chunkrest = chunkrest - chunk1;
                if (chunkrest > 0x2000) chunk1 = 0x2000; else chunk1 = chunkrest;
                page++;
            } while (chunkrest > 0);
        }

        if (nBytes > (blockLen - 2)) {
            Z80::setFlags(0x50);
        } else {
            Z80::Xor(readByteFile(tape));
            Z80::Cp(0x01);
        }

        if (tapeCurBlock < (tapeNumBlocks - 1)) {
            tapeCurBlock++;
        } else {
            tapeCurBlock = 0;
            f_lseek(tape, 0);
        }

        Z80::setRegIX(addr);
        Z80::setRegDE(nBytes - (blockLen - 2));

        return true;
    }

    if (tapeFileType == TAPE_FTYPE_PZX) {
        FIL* tape = &Tape::tape;
        int savedBlock = tapeCurBlock;
        FSIZE_t savedPos = f_tell(tape);
        // Skip non-DATA blocks to find next DATA block
        while (tapeCurBlock < tapeNumBlocks) {
            CalcPZXBlockPos(tapeCurBlock);
            uint32_t tag, size;
            PZX_BlockLen(tag, size);
            if (tag == 0x41544144) break; // "DATA" in LE
            tapeCurBlock++;
        }
        if (tapeCurBlock >= tapeNumBlocks) {
            // No DATA block left — a tape of raw PULS (DanD.pzx is one 588 KB PULS
            // block): play it for real, or the ROM waits on a stopped tape for ever.
            tapeCurBlock = savedBlock;
            f_lseek(tape, savedPos);
            flashPlayFallback();
            return false;
        }
        // Re-seek and read DATA block header
        CalcPZXBlockPos(tapeCurBlock);
        uint32_t tag, size;
        PZX_BlockLen(tag, size);
        uint32_t count_field = readByteFile(tape) | (readByteFile(tape) << 8) |
                               (readByteFile(tape) << 16) | (readByteFile(tape) << 24);
        uint32_t bitCount = count_field & 0x7FFFFFFF;
        uint16_t tailLen = readByteFile(tape) | (readByteFile(tape) << 8);
        uint8_t p0 = readByteFile(tape);
        uint8_t p1 = readByteFile(tape);
        // Check if standard encoding suitable for flash load
        if (p0 != 2 || p1 != 2) {
            tapeCurBlock = savedBlock;
            f_lseek(tape, savedPos);
            flashPlayFallback();
            return false;
        }
        // Read pulse sequences
        uint16_t s0 = readByteFile(tape) | (readByteFile(tape) << 8);
        uint16_t s0b = readByteFile(tape) | (readByteFile(tape) << 8);
        uint16_t s1 = readByteFile(tape) | (readByteFile(tape) << 8);
        uint16_t s1b = readByteFile(tape) | (readByteFile(tape) << 8);
        // Now at data bytes
        uint16_t blockLen = (bitCount + 7) / 8;
        uint8_t tapeFlag = readByteFile(tape);

        if (Z80::getRegAx() != tapeFlag) {
            Z80::setFlags(0x00);
            Z80::setRegA(Z80::getRegAx() ^ tapeFlag);
            if (tapeCurBlock < (tapeNumBlocks - 1)) {
                tapeCurBlock++;
            } else {
                tapeCurBlock = 0;
                f_lseek(tape, 0);
            }
            return true;
        }

        int nBytes = Z80::getRegDE();

        // The DATA block carries more than the ROM asked for (Wizball: a 155-byte
        // BASIC over a 35384-byte block, the rest read on by a loader through the
        // ROM's LD-EDGE right away). The ROM's share is flash-loaded and the rest
        // PLAYS at once from where the ROM stopped — the continuation below,
        // started immediately instead of waiting for 200 polls of a RAM loader
        // (Wizball's polls run in ROM and give up long before that). The whole
        // block used to be Play()ed from its pilot instead, same as TAP until
        // 2026-10-24.
        const bool contNow = blockLen - 1 > nBytes + 1;

        Z80::setRegA(tapeFlag);

        int count = 0;
        int addr = Z80::getRegIX();

        int addr2 = addr & 0x1fff;
        uint8_t page = addr >> 13;

        // Limit read to what ROM requested or block has (minus flag)
        int readLen = nBytes < (blockLen - 1) ? nBytes : (blockLen - 1);

        if ((addr2 + readLen) <= 0x2000) {
            UINT br;
            MemESP::ensureResident(page); // accessor bank → real frame before raw f_read
            uint8_t* p = MemESP::ramCurrent[page];
            if ( p < (uint8_t*)0x11000000 || (page <= 1 && !MemESP::page0ram) ) {
                f_lseek(tape, f_tell(tape) + readLen);
            } else {
                MemESP::ensureResident(page);
                    mem_desc_t::mark_bank_dirty(page); // direct write past writebyte
                f_read(tape, &p[addr2], readLen, &br);
            }
            while (count < readLen) {
                Z80::Xor(MemESP::readbyte(addr));
                addr = (addr + 1) & 0xffff;
                count++;
            }
        } else {
            int chunk1 = 0x2000 - addr2;
            int chunkrest = readLen;
            do {
                if (chunk1 > chunkrest) chunk1 = chunkrest;
                if ((page > 1) && (page < 8)) {
                    UINT br;
                    MemESP::ensureResident(page);
                    mem_desc_t::mark_bank_dirty(page); // direct write past writebyte
                    f_read(tape, &MemESP::ramCurrent[page][addr2], chunk1, &br);
                    for (int i=0; i < chunk1; i++) {
                        Z80::Xor(MemESP::readbyte(addr));
                        addr = (addr + 1) & 0xffff;
                        count++;
                    }
                } else {
                    for (int i=0; i < chunk1; i++) {
                        Z80::Xor(readByteFile(tape));
                        addr = (addr + 1) & 0xffff;
                        count++;
                    }
                }
                addr2 = 0;
                chunkrest -= chunk1;
                chunk1 = chunkrest > 0x2000 ? 0x2000 : chunkrest;
                page++;
            } while (chunkrest > 0);
        }

        // Checksum: read next byte (parity) and verify
        if (nBytes > (blockLen - 2)) {
            Z80::setFlags(0x50);
        } else {
            Z80::Xor(readByteFile(tape));
            Z80::Cp(0x01);
        }

        Z80::setRegIX(addr);
        Z80::setRegDE(nBytes > (blockLen - 2) ? nBytes - (blockLen - 2) : 0);

        // Check if DATA block has remaining data after what ROM loaded
        // (happens when PZX packs multiple tape segments into one DATA block)
        int totalConsumed = 1 + readLen; // flag + data bytes read
        if (nBytes <= (blockLen - 2)) totalConsumed++; // checksum byte also read
        int remainBytes = blockLen - totalConsumed;

        if (remainBytes > 0) {
            // Set up real-mode continuation for remaining data
            // (e.g. custom loader reads rest via port 0xFE)
            uint8_t lastBits = bitCount & 7;
            pzxS0[0] = s0; pzxS0[1] = s0b;
            pzxS1[0] = s1; pzxS1[1] = s1b;
            pzxP0 = 2; pzxP1 = 2;
            pzxTailLen = tailLen;
            // Read() calls GetBlock at the end of this block; nothing has Play()ed
            // this tape yet, so the pointer may still be another tape's.
            GetBlock = &PZX_GetBlock;
            tapeBit0PulseLen = s0;
            tapeBit1PulseLen = s1;
            tapeBit0PulseLen2 = s0b;
            tapeBit1PulseLen2 = s1b;
            tapebufByteCount = 0;
            tapeBlockLen = remainBytes;
            tapeLastByteUsedBits = lastBits ? lastBits : 8;
            tapeBitMask = 0x80;
            tapeEndBitMask = 0x80;
            if (remainBytes == 1 && tapeLastByteUsedBits < 8)
                tapeEndBitMask >>= tapeLastByteUsedBits;
            tapeBlkPauseLen = 0;
            tapeCurByte = readByteFile(tape);
            tapeEarBit = (count_field >> 31) & 1;
            tapePhase = TAPE_PHASE_DATA1;
            tapeNext = tapeCurByte & tapeBitMask ? tapeBit1PulseLen : tapeBit0PulseLen;
            if (contNow) {
                pzxFlashCont = false;
                tapFlashCont = true;          // the traps keep it playing
                s_tapContBlock = tapeCurBlock;
                tapeStatus = TAPE_LOADING;
                tapeStart = tapeClock();
                wearReset();
            } else {
                pzxFlashCont = true; // auto-start will activate without calling Play()
            }

        } else {
            // Full block consumed
            if (tapeCurBlock < (tapeNumBlocks - 1)) {
                tapeCurBlock++;
            } else {
                tapeCurBlock = 0;
                f_lseek(tape, 0);
            }
        }

        return true;
    }

    if (!tape.obj.fs) {
        string fname = FileUtils::TAP_Path + tapeFileName;
        if (f_open(&tape, fname.c_str(), FA_READ) != FR_OK) {
            return false;
        }
    }
    CalcTapBlockPos(tapeCurBlock);

    // printf("--< BLOCK: %d >--------------------------------\n",(int)tapeCurBlock);
    FIL* tape = &Tape::tape;
    uint16_t blockLen=(readByteFile(tape) | (readByteFile(tape) <<8));
    uint8_t tapeFlag = readByteFile(tape);

    if (Z80::getRegAx() != tapeFlag) {
        Z80::setFlags(0x00);
        Z80::setRegA(Z80::getRegAx() ^ tapeFlag);
        if (tapeCurBlock < (tapeNumBlocks - 1)) {
            tapeCurBlock++;
            CalcTapBlockPos(tapeCurBlock);
            return true;
        } else {
            tapeCurBlock = 0;
            f_lseek(tape, 0);
            return false;
        }
    }

    int nBytes = Z80::getRegDE();  // Lenght

    // The block carries more than the ROM asked for (blockLen - 2 > nBytes). The rest
    // may be for a custom loader that goes on reading the SAME block in real time
    // (Wizball: a 155-byte BASIC over a 35384-byte block), or plain junk nobody reads
    // (Byte's "Buran": 1544 of a 2169-byte BASIC block). The ROM's share is
    // flash-loaded either way and the rest PLAYS from where the ROM stopped, as on
    // a real deck (TAP_ContinueFrom below). It used to Play() the whole block from
    // its pilot, which made every such block load in real time (hw 2026-10-24).
    const bool contRest = blockLen - 2 > nBytes;

    // La paridad incluye el byte de flag
    Z80::setRegA(tapeFlag);

    int count = 0;
    int addr = Z80::getRegIX();    // Address start
    int addr2 = addr & 0x1fff;
    uint8_t page = addr >> 13;

    // printf("nBytes: %d\n",nBytes);

    if ((addr2 + nBytes) <= 0x2000) {

        // printf("Case 1\n");
        UINT br;
        MemESP::ensureResident(page); // accessor bank → real frame before raw f_read
        uint8_t* p = MemESP::ramCurrent[page];
        // A request longer than the block (HGFXHAM8 asks #5000 for 193 bytes)
        // stores only what the tape has: data + the parity byte.
        const int rd = nBytes > (blockLen - 1) ? (blockLen - 1) : nBytes;
        if ( p < (uint8_t*)0x11000000 || (page <= 1 && !MemESP::page0ram) ) {
            f_lseek(tape, f_tell(tape) + rd);
        } else {
            MemESP::ensureResident(page);
                    mem_desc_t::mark_bank_dirty(page); // direct write past writebyte
            f_read(tape, &p[addr2], rd, &br);
        }

        while ((count < nBytes) && (count < blockLen - 1)) {
            Z80::Xor(MemESP::readbyte(addr));
            addr = (addr + 1) & 0xffff;
            count++;
        }

    } else {

        // printf("Case 2\n");

        int chunk1 = 0x2000 - addr2;
        int chunkrest = nBytes > (blockLen - 1) ? (blockLen - 1) : nBytes;

        do {
            if (chunk1 > chunkrest) chunk1 = chunkrest;   // short block inside the first page

            if ((page > 1) && (page < 8)) {
                UINT br;
                MemESP::ensureResident(page);
                    mem_desc_t::mark_bank_dirty(page); // direct write past writebyte
                f_read(tape, &MemESP::ramCurrent[page][addr2], chunk1, &br);

                for (int i=0; i < chunk1; i++) {
                    Z80::Xor(MemESP::readbyte(addr));
                    addr = (addr + 1) & 0xffff;
                    count++;
                }

            } else {

                for (int i=0; i < chunk1; i++) {
                    Z80::Xor(readByteFile(tape));
                    addr = (addr + 1) & 0xffff;
                    count++;
                }

            }

            addr2 = 0;
            chunkrest = chunkrest - chunk1;
            if (chunkrest > 0x2000) chunk1 = 0x2000; else chunk1 = chunkrest;
            page++;

        } while (chunkrest > 0);

    }

    if (nBytes > (blockLen - 2)) {
        // Hay menos bytes en la cinta de los indicados en DE
        // En ese caso habrá dado un error de timeout en LD-SAMPLE (0x05ED)
        // que se señaliza con CARRY==reset & ZERO==set
        Z80::setFlags(0x50);
    } else {
        Z80::Xor(readByteFile(tape)); // Byte de paridad
        Z80::Cp(0x01);
    }

    if (contRest) {
        // Flag (0), nBytes of data and the byte LD-BYTES took as parity are gone;
        // the deck runs on from the next one.
        Z80::setRegIX(addr);
        Z80::setRegDE(0);
        TAP_ContinueFrom(tapeCurBlock, (uint32_t)nBytes + 2);
        return true;
    }

    if (tapeCurBlock < (tapeNumBlocks - 1)) {
        tapeCurBlock++;
        if (nBytes != (blockLen -2)) CalcTapBlockPos(tapeCurBlock);
    } else {
        tapeCurBlock = 0;
        f_lseek(tape, 0);
    }

    Z80::setRegIX(addr);
    Z80::setRegDE(nBytes - (blockLen - 2));

    return true;

}

// Cerikopik FlashLoad: instant load for Byte magazine custom speedloader.
// The Cerikopik loader at 0xFE00 reads tape data with its own protocol and
// decrypts each byte using: decoded = ((raw ^ 0x87) + KEY1) ^ KEY2
//   KEY1 = static key at [0xFEA3] (unique per game/tape)
//   KEY2 = flag byte from TAP block (first byte, not stored to memory)
// We read the TAP block, apply the same decryption, and write directly to (IX).
bool Tape::CerikopikFlashLoad() {

    FIL* tp = &Tape::tape;
    if (!flashSkipPlayingBlock()) return false;
    uint16_t blockLen;
    uint8_t tapeFlag;

    if (tapeFileType == TAPE_FTYPE_TZX) {

        uint8_t foundId = 0;
        while (tapeCurBlock < tapeNumBlocks) {
            CalcTZXBlockPos(tapeCurBlock);
            foundId = readByteFile(tp);
            if (foundId == 0x10 || foundId == 0x14) break;
            tapeCurBlock++;
        }
        if (tapeCurBlock >= tapeNumBlocks) return false;
        CalcTZXBlockPos(tapeCurBlock);
        foundId = readByteFile(tp);
        if (foundId == 0x10) {
            readByteFile(tp); readByteFile(tp); // pause
            blockLen = (readByteFile(tp) | (readByteFile(tp) << 8));
        } else {
            readByteFile(tp); readByteFile(tp); // b0
            readByteFile(tp); readByteFile(tp); // b1
            readByteFile(tp);                   // lastbits
            readByteFile(tp); readByteFile(tp); // pause
            blockLen = (readByteFile(tp) | (readByteFile(tp) << 8));
            readByteFile(tp);                   // 3rd byte of 24-bit len
        }
        tapeFlag = readByteFile(tp);

    } else if (tapeFileType == TAPE_FTYPE_TAP) {

        if (!tp->obj.fs) {
            string fname = FileUtils::TAP_Path + tapeFileName;
            if (f_open(tp, fname.c_str(), FA_READ) != FR_OK) {
                return false;
            }
        }
        CalcTapBlockPos(tapeCurBlock);

        blockLen = (readByteFile(tp) | (readByteFile(tp) << 8));
        tapeFlag = readByteFile(tp);

    } else {
        return false;
    }

    // Read decryption keys from Z80 memory (loader resident at 0xFE00)
    uint8_t key1 = MemESP::readbyte(0xFEA3);  // static key (e.g. 0x6E)
    uint8_t key2 = tapeFlag;                    // flag byte used as XOR key

    // Destination from Z80 registers
    int addr = Z80::getRegIX();
    int dataLen = blockLen - 2;  // exclude flag byte and checksum

    // Decrypt and write each data byte to Z80 memory
    for (int i = 0; i < dataLen; i++) {
        uint8_t raw = readByteFile(tp);
        uint8_t step1 = raw ^ 0x87;
        uint8_t step2 = (step1 + key1) & 0xFF;
        uint8_t decoded = step2 ^ key2;
        MemESP::writebyte(addr, decoded);
        addr = (addr + 1) & 0xFFFF;
    }

    // Skip checksum byte
    readByteFile(tp);

    // Advance to next block
    if (tapeCurBlock < (tapeNumBlocks - 1)) {
        tapeCurBlock++;
    } else {
        tapeCurBlock = 0;
        f_lseek(tp, 0);
    }

    // Update IX to point past loaded data
    Z80::setRegIX(addr);

    return true;
}

// Jumping Jack Cerikopik variant: different loader at 0xFE00 with NO encryption.
// Signature: F3 ED 73 17 FE 31 80 FF (DI / LD (0xFE17),SP / LD SP,0xFF80)
// Two modes determined by JP target at (0xFE66):
//   0xFE68 = screen format: [H][L][attr→(H:L)][8×bitmap→screen]...[0xFF][tail]
//            Animated loading: 1 group per ~205128 T-states (real tape speed).
//   0xFEC5 = sequential: all bytes go to (IX), loaded instantly.
// Returns: 0 = not applicable, 1 = screen group loaded (in progress), 2 = done.
// JJ screen animation state
bool Tape::jjScreenAnimating = false;
static uint32_t jjScreenBlockLen = 0;
static uint32_t jjScreenBytesRead = 0;
static uint64_t jjScreenLastTs = 0;
// Real tape timing: 205128T per 11-byte group, quartered for 4× speed animation
static const uint32_t JJ_TSTATES_PER_GROUP = 205128 >> 2;

int Tape::JJFlashLoad() {

    FIL* tp = &Tape::tape;

    if (tapeFileType != TAPE_FTYPE_TZX) return 0;

    // If screen animation is in progress, continue loading groups
    if (jjScreenAnimating) {
        // Throttle: wait until enough T-states have elapsed for next group
        uint64_t now = tapeClock();
        if (now - jjScreenLastTs < JJ_TSTATES_PER_GROUP) return 1; // not yet, still in progress

        // Load one group
        if (jjScreenBytesRead < jjScreenBlockLen) {
            uint8_t hByte = readByteFile(tp); jjScreenBytesRead++;
            if (hByte == 0xFF) {
                // End marker — consume tail bytes
                while (jjScreenBytesRead < jjScreenBlockLen) {
                    readByteFile(tp); jjScreenBytesRead++;
                }
            } else if (jjScreenBytesRead + 10 <= jjScreenBlockLen) {
                uint8_t lByte = readByteFile(tp); jjScreenBytesRead++;
                uint8_t attrByte = readByteFile(tp); jjScreenBytesRead++;
                MemESP::writebyte((hByte << 8) | lByte, attrByte);

                uint8_t bmpH = ((hByte & 0x03) << 3) | 0x40;
                uint16_t bmpAddr = (bmpH << 8) | lByte;
                for (int line = 0; line < 8; line++) {
                    MemESP::writebyte(bmpAddr, readByteFile(tp));
                    bmpAddr = ((bmpAddr + 0x100) & 0xFF00) | (bmpAddr & 0xFF);
                    jjScreenBytesRead++;
                }
                jjScreenLastTs = now;
                return 1; // group loaded, still in progress
            }
        }

        // Screen loading complete — finalize
        jjScreenAnimating = false;
        MemESP::writebyte(0xFE66, 0xC5); // self-patch to sequential
        MemESP::writebyte(0xFE67, 0xFE);
        if (tapeCurBlock < (tapeNumBlocks - 1)) tapeCurBlock++;
        else { tapeCurBlock = 0; f_lseek(tp, 0); }
        Z80::setRegPC(0x50C0);
        return 2; // done
    }

    uint16_t jpTarget = MemESP::readbyte(0xFE66) | (MemESP::readbyte(0xFE67) << 8);
    if (jpTarget != 0xFE68 && jpTarget != 0xFEC5) return 0;
    if (!flashSkipPlayingBlock()) return 0;

    // Find next Pure Data (0x14) or Standard (0x10) block, skip metadata
    uint8_t foundId = 0;
    while (tapeCurBlock < tapeNumBlocks) {
        CalcTZXBlockPos(tapeCurBlock);
        foundId = readByteFile(tp);
        if (foundId == 0x10 || foundId == 0x14) break;
        tapeCurBlock++;
    }
    if (tapeCurBlock >= tapeNumBlocks) return 0;

    // Read block header to get data length
    CalcTZXBlockPos(tapeCurBlock);
    foundId = readByteFile(tp);
    uint32_t blockLen;
    if (foundId == 0x10) {
        readByteFile(tp); readByteFile(tp); // pause
        blockLen = (readByteFile(tp) | (readByteFile(tp) << 8));
    } else {
        readByteFile(tp); readByteFile(tp); // b0
        readByteFile(tp); readByteFile(tp); // b1
        readByteFile(tp);                   // lastbits
        readByteFile(tp); readByteFile(tp); // pause
        blockLen = (readByteFile(tp) | (readByteFile(tp) << 8) | (readByteFile(tp) << 16));
    }


    if (jpTarget == 0xFE68) {
        // Screen format — start incremental loading
        jjScreenAnimating = true;
        jjScreenBlockLen = blockLen;
        jjScreenBytesRead = 0;
        jjScreenLastTs = tapeClock();
        return 1; // first call, no group loaded yet (next call will load first group)

    } else {
        // Sequential format (0xFEC5): all bytes go to (IX), loaded instantly.
        // Save unwind info BEFORE writing data — the write may overwrite the
        // loader at 0xFE00+ (e.g. Saboteur 2 loads 39925 bytes to 0x620C,
        // reaching 0xFE00 and destroying the saved SP at 0xFE17).
        uint16_t savedSP = MemESP::readbyte(0xFE17) |
                           (MemESP::readbyte(0xFE18) << 8);

        int addr = Z80::getRegIX();
        for (uint32_t i = 0; i < blockLen; i++) {
            MemESP::writebyte(addr, readByteFile(tp));
            addr = (addr + 1) & 0xFFFF;
        }
        Z80::setRegIX(addr);

        if (tapeCurBlock < (tapeNumBlocks - 1)) tapeCurBlock++;
        else { tapeCurBlock = 0; f_lseek(tp, 0); }

        // Unwind: restore SP and jump to caller's return address.
        // Can't use memory at 0xFE15 (EI;RET) — it may be overwritten.
        // Instead, do the unwind directly: restore SP, enable interrupts,
        // pop return address and jump to it.
        Z80::setRegSP(savedSP);
        uint16_t retAddr = MemESP::readbyte(savedSP) |
                           (MemESP::readbyte((savedSP + 1) & 0xFFFF) << 8);
        Z80::setRegSP((savedSP + 2) & 0xFFFF);
        Z80::setIFF1(true);
        Z80::setIFF2(true);
        Z80::setRegPC(retAddr);


        return 2; // done — unwind already performed
    }
}

// Called from port 0xFE read handler. Handles all tape-related logic:
// - Cerikopik FlashLoad detection (PC >= 0xFE00, Byte ROM)
// - Jumping Jack variant detection (different signature at 0xFE00)
// - Generic auto-start for other custom loaders
// - Normal tape Read() when loading
// Returns true if the caller should suppress the tape signal (return port
// data immediately without any further processing).
bool Tape::TapePortRead() {
    static uint16_t loopPC = 0;
    static uint16_t loopCount = 0;

    // Unwind Cerikopik loader stack to 0xFE04 (EI; RET) after FlashLoad.
    // The loader entry is: DI / CALL 0xFE06, so 0xFE04 is always on the stack.
    auto cerikUnwind = []() {
        uint16_t sp = Z80::getRegSP();
        for (int i = 0; i < 8; i++) {
            uint16_t ret = MemESP::readbyte(sp) |
                           (MemESP::readbyte((sp + 1) & 0xFFFF) << 8);
            if (ret == 0xFE04) {
                Z80::setRegSP((sp + 2) & 0xFFFF);
                Z80::setRegPC(0xFE04);
                break;
            }
            sp = (sp + 2) & 0xFFFF;
        }
    };

    // True when PC sits just after an `IN A,(n)` whose result is tested the way
    // a tape edge poll does: RRA / RLCA / AND n with bit 5 or 6 / BIT 6,A.
    // Keyboard scans (XOR/CPL/AND 0x1F) don't match. This is the signature the
    // generic turbo autostart below arms on, and it also means "a RAM loader is
    // polling the tape right now" — whatever address it was assembled for.
    auto isTapeEdgePoll = [](uint16_t pc) -> bool {
        // The 0x4000 floor keeps the Sinclair ROM's own keyboard reads from looking
        // like tape edges. On a TC2068 it is simply wrong while the SCLD has the
        // EX-ROM in that slot: page 0 is then not the HOME ROM at all, and the
        // machine's whole tape loader lives there (LD-SAMPLE at EX-ROM 0x00D5:
        // LD A,0x7F / IN A,(#FE) / RRA / RET NC — the 48K idiom this very test
        // matches). Without this the tape is stopped at every pilot tone and never
        // restarted, so a multi-block TAP stalls after the first block.
        const bool exromHere = g_timex_mmu && Timex::exromSel && Timex::rd[pc >> 13];
        if ((pc < 0x4000 && !exromHere) || MemESP::readbyte(pc - 2) != 0xDB) return false;
        return edgeTestOps(MemESP::readbyte(pc), MemESP::readbyte(pc + 1));
    };

    // Signature check for Cerikopik/JJ turbo loaders installed at 0xFE00.
    // Only active in fast mode (fastLoadOn(): Config::flashload with tape wear off).
    bool loaderCommon = (tapeFileType == TAPE_FTYPE_TAP || tapeFileType == TAPE_FTYPE_TZX) &&
        tapeCurBlock > 0 && tapeCurBlock < tapeNumBlocks &&
        MemESP::readbyte(0xFE00) == 0xF3;  // DI at 0xFE00

    // Standard Cerikopik: DI / CALL 0xFE06 / EI / RET
    bool isCerikopikCandidate = loaderCommon && fastLoadOn() &&
        MemESP::readbyte(0xFE01) == 0xCD &&  // CALL nn
        MemESP::readbyte(0xFE02) == 0x06 &&
        MemESP::readbyte(0xFE03) == 0xFE &&  // 0xFE06
        MemESP::readbyte(0xFE04) == 0xFB &&  // EI
        MemESP::readbyte(0xFE05) == 0xC9;    // RET

    // Jumping Jack variant: DI / LD (0xFE17),SP / LD SP,0xFF80
    bool isJJCandidate = loaderCommon && fastLoadOn() &&
        tapeFileType == TAPE_FTYPE_TZX &&
        MemESP::readbyte(0xFE01) == 0xED &&  // ED prefix
        MemESP::readbyte(0xFE02) == 0x73 &&  // LD (nn),SP
        MemESP::readbyte(0xFE03) == 0x17 &&
        MemESP::readbyte(0xFE04) == 0xFE &&  // 0xFE17
        MemESP::readbyte(0xFE05) == 0x31 &&  // LD SP,nn
        MemESP::readbyte(0xFE06) == 0x80 &&
        MemESP::readbyte(0xFE07) == 0xFF;    // 0xFF80

    // Note: JJ unwind for sequential mode is now done inside JJFlashLoad
    // (before data write, since the write may overwrite the loader at 0xFE00+).

    uint16_t pc = Z80::getRegPC();

    if (tapeStatus == TAPE_LOADING) {
        // Cerikopik/JJ loader at 0xFE00+: suppress tape so edge detection
        // loops exhaust the B counter (~255 iters), then trigger FlashLoad.
        if ((isCerikopikCandidate || isJJCandidate) && pc >= 0xFE00) {
            // During JJ screen animation, call JJFlashLoad on every port read
            // (timing throttle is inside JJFlashLoad). Must not wait for 200-count
            // because the edge detection loop has B=0xC1 (~193) iterations before
            // timeout — if we wait for 200, the loader exits and returns to BASIC.
            if (isJJCandidate && jjScreenAnimating) {
                int jjResult = JJFlashLoad();
                if (jjResult == 2) {
                    tapeEarBit = 0;
                    tapeStatus = TAPE_STOPPED;
                    tapePhase = TAPE_PHASE_STOPPED;
                }
                return true;
            }
            if (pc == loopPC) {
                if (++loopCount > 200) {
                    loopCount = 0;
                    if (isCerikopikCandidate) {
                        if (CerikopikFlashLoad()) {
                            tapeEarBit = 0;
                            tapeStatus = TAPE_STOPPED;
                            tapePhase = TAPE_PHASE_STOPPED;
                            cerikUnwind();
                        }
                    } else {
                        int jjResult = JJFlashLoad();
                        if (jjResult == 2) { // block complete
                            tapeEarBit = 0;
                            tapeStatus = TAPE_STOPPED;
                            tapePhase = TAPE_PHASE_STOPPED;
                        }
                        // jjResult==1: screen animation in progress, keep suppressing
                    }
                }
            } else { loopPC = pc; loopCount = 1; }
            return true; // suppress tape signal
        }
        // ROM is waiting for pilot tone while tape is in inter-block pause
        // (e.g. long TZX pause). Skip the pause and start the next block.
        // For PZX: only allow pause-skip when in ROM (pc < 0x4000),
        // because PZX PAUS blocks between turbo sections must play out
        // fully — turbo loaders rely on these pauses for initialization.
        // Allow pause-skip for short pauses (ROM loader waiting for next block).
        // Don't skip long pauses (>1000ms) — they're intentional gaps for BASIC
        // code to run between loading stages (e.g. Hollywood Poker 1817ms gap).
        if (tapePhase == TAPE_PHASE_PAUSE &&
            (tapeFileType != TAPE_FTYPE_PZX || pc < 0x4000) &&
            tapeBlkPauseLen <= 3500000) { // 3500000 T = 1000ms
            if (pc == loopPC) {
                if (++loopCount > 200) {
                    loopCount = 0;
                    tapeCurBlock++;
                    Play();
                    Read();
                    // Stop immediately if next block is pilot/sync tone and we're not in a loader.
                    // Turbo autostart will resume Play() when the loader starts polling.
                    // Skip if pc is in ROM LD-EDGE area (custom loaders call CALL 0x05E7)
                    if (!isCerikopikCandidate && !isJJCandidate &&
                        pc < 0xFE00 && !(pc >= 0x05E3 && pc <= 0x05F5) &&
                        !isTapeEdgePoll(pc) &&
                        tapePhase == TAPE_PHASE_PURETONE) {
                        tapeStatus = TAPE_STOPPED;
                        tapePhase = TAPE_PHASE_STOPPED;
                        tapeEarBit = 0;
                    }
                }
            } else { loopPC = pc; loopCount = 1; }
            return false;
        }
        loopPC = 0; loopCount = 0;
        Read();
        // If tape advanced into a turbo pilot block (PureTone) while non-turbo
        // code is running: stop the tape. Turbo autostart will resume Play()
        // from this block when the turbo loader starts polling.
        // Skip if pc is in ROM LD-EDGE area (0x05E3-0x05F5) — custom loaders
        // like Hollywood Poker call ROM LD-EDGE-1/2 (CALL 0x05E7) and pc lands
        // in ROM while the actual loader is at 0xFF80+.
        // Skip too if pc is an active tape-edge poll: a RAM loader living below
        // 0xFE00 (Bleepload sits at 0xCD00) is reading the tone right now, and
        // stopping/replaying it never lets the loader collect the ~200 unbroken
        // pilot pulses it needs to lock on.
        if (!isCerikopikCandidate && !isJJCandidate &&
            pc < 0xFE00 && !(pc >= 0x05E3 && pc <= 0x05F5) &&
            !isTapeEdgePoll(pc) &&
            tapePhase == TAPE_PHASE_PURETONE) {
            tapeStatus = TAPE_STOPPED;
            tapePhase = TAPE_PHASE_STOPPED;
            tapeEarBit = 0;
        }

    } else if (tapeFileType != TAPE_FTYPE_EMPTY && tapeFileName != "none") {
        // During JJ screen animation (tape stopped path), call every port read
        if (isJJCandidate && jjScreenAnimating && pc >= 0xFE00) {
            JJFlashLoad();
            return false;
        }
        // PZX FlashLoad partial continuation: tape data is set up, just
        // needs to start playing. Activate after 200 polls (same as auto-start)
        // but skip Play() to preserve the DATA1 phase and file position.
        if (pzxFlashCont && pc >= 0x4000) {
            if (pc == loopPC) {
                if (++loopCount > 200) {
                    loopCount = 0;
                    pzxFlashCont = false;
                    tapeStatus = TAPE_LOADING;
                    tapeStart = tapeClock();
                    Read();
                }
            } else { loopPC = pc; loopCount = 1; }
            return false;
        }
        // A CSW is one "block" (number 0), and block 0 of a TAP/TZX is normally
        // started by the fast load or the user. A CSW has no fast load, so the
        // ROM / RAM loader polling the ear is what starts it — e.g. NextZXOS'
        // Tape Loader resets into its 128K personality and then waits in
        // LD-EDGE with the tape stopped. Respects the Auto-start setting.
        const bool cswAuto = tapeFileType == TAPE_FTYPE_CSW && Config::tape_autostart;
        if (pc == loopPC) {
            if (++loopCount > 200) {
                loopCount = 0;
                if (isCerikopikCandidate && pc >= 0xFE00) {
                    // Cerikopik FlashLoad (tape stopped, loader polls without tape)
                    if (CerikopikFlashLoad()) cerikUnwind();
                } else if (isJJCandidate && pc >= 0xFE00) {
                    // JJ FlashLoad (tape stopped, unwind done inside)
                    JJFlashLoad();
                } else if (loaderCommon && !fastLoadOn() && pc >= 0xFE00) {
                    // Turbo loader detected but fast mode is off (flashload off, or
                    // tape wear on, which ignores it) — auto-start the tape so the
                    // loader can read edges directly from the tape signal.
                    tapeAutoPlay = true;
                    Play();
                    Read();
                } else if ((tapeCurBlock > 0 || cswAuto) && (pc >= 0x05E3 && pc <= 0x05F5)) {
                    // ROM LD-EDGE area — custom loaders call CALL 0x05E7
                    // for edge detection (e.g. Hollywood Poker).
                    tapeAutoPlay = true;
                    Play();
                    Read();
                } else if ((tapeCurBlock > 0 || cswAuto) && isTapeEdgePoll(pc)) {
                    // Generic auto-start for RAM-based custom tape loaders.
                    // Only triggers on IN A,(n) (0xDB) followed by an edge test —
                    // IN r,(C) (0xED prefix) and keyboard scans (XOR/CPL/AND 0x1F)
                    // don't match, which is what keeps gameplay from auto-starting
                    // the tape. See isTapeEdgePoll above.
                    tapeAutoPlay = true;
                    Play();
                    Read();
                }
            }
        } else { loopPC = pc; loopCount = 1; }
    }
    return false;
}
