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

#ifndef Tape_h
#define Tape_h

#include <inttypes.h>
#include <vector>
#include <string>
#include "fatfs/ff.h"

using namespace std;

// Tape file types
#define TAPE_FTYPE_EMPTY 0
#define TAPE_FTYPE_TAP 1
#define TAPE_FTYPE_TZX 2
#define TAPE_FTYPE_WAV 3
#define TAPE_FTYPE_MP3 4
#define TAPE_FTYPE_PZX 5
#define TAPE_FTYPE_CSW 6  // standalone .csw (Tape_CSW.cpp)
#define TAPE_FTYPE_EPTE 7 // Enterprise EPTE tape image (Tape_EPTE.cpp)
#define PZX_MAX_PULSES 16  // max pulses per symbol in PZX DATA block

// Tape status definitions
#define TAPE_STOPPED 0
#define TAPE_LOADING 1

// Saving status
#define SAVE_STOPPED 0
#define TAPE_SAVING 1

// Tape phases
#define TAPE_PHASE_STOPPED 0
#define TAPE_PHASE_SYNC 1
#define TAPE_PHASE_SYNC1 2
#define TAPE_PHASE_SYNC2 3
#define TAPE_PHASE_DRB 4
#define TAPE_PHASE_PAUSE 5
#define TAPE_PHASE_TAIL 6
#define TAPE_PHASE_DATA1 7
#define TAPE_PHASE_DATA2 8
#define TAPE_PHASE_PURETONE 9
#define TAPE_PHASE_PULSESEQ 10
#define TAPE_PHASE_CSW 11
#define TAPE_PHASE_GDB_PILOTSYNC 12
#define TAPE_PHASE_GDB_DATA 13

#define TAPE_PHASE_TAIL_GDB 14
#define TAPE_PHASE_PAUSE_GDB 15
#define TAPE_PHASE_TAIL_LEN_GDB 945

#define TAPE_PHASE_END 16
#define TAPE_PHASE_PZX_PULS 17
#define TAPE_PHASE_PZX_DATA 18
#define TAPE_PHASE_CSWF 19     // standalone .csw pulse stream
#define TAPE_PHASE_EPTEF 20    // Enterprise EPTE pulse stream

// Tape sync phases lenght in microseconds
#define TAPE_SYNC_LEN 2168 // 620 microseconds for 2168 tStates (48K)
#define TAPE_SYNC1_LEN 667 // 190 microseconds for 667 tStates (48K)
#define TAPE_SYNC2_LEN 735 // 210 microseconds for 735 tStates (48K)

#define TAPE_HDR_LONG 8063   // Header sync lenght in pulses
#define TAPE_HDR_SHORT 3223  // Data sync lenght in pulses

#define TAPE_BIT0_PULSELEN 855 // tstates = 244 ms, lenght of pulse for bit 0
#define TAPE_BIT1_PULSELEN 1710 // tstates = 488 ms, lenght of pulse for bit 1

#define TAPE_PHASE_TAIL_LEN 7000 // 7000 -> 2 ms. (It seems more solid with some loader than 1 ms.)

#define TAPE_BLK_PAUSELEN 3500000UL // 1000 ms. of pause between blocks

// Tape sync phases lenght in microseconds for Rodolfo Guerra ROMs
#define TAPE_SYNC_LEN_RG 1408 // 620 microseconds for 2168 tStates (48K)
#define TAPE_SYNC1_LEN_RG 397 // 190 microseconds for 667 tStates (48K)
#define TAPE_SYNC2_LEN_RG 317 // 210 microseconds for 735 tStates (48K)

#define TAPE_HDR_LONG_RG 4835   // Header sync lenght in pulses
#define TAPE_HDR_SHORT_RG 1930  // Data sync lenght in pulses

#define TAPE_BIT0_PULSELEN_RG 325 // tstates = 244 ms, lenght of pulse for bit 0
#define TAPE_BIT1_PULSELEN_RG 649 // tstates = 488 ms, lenght of pulse for bit 1

#define TAPE_BLK_PAUSELEN_RG 1113000UL // 318 ms.

#define TAPE_LISTING_DIV 16

#define CHUNK_SIZE 1024
struct TZXBlock {
    uint8_t BlockType;   
    char FileName[11];
    uint16_t PauseLenght;
    uint32_t BlockLenght;
};

struct Symdef {
    uint8_t SymbolFlags;
    uint16_t* PulseLenghts;
};

struct Prle {
    uint8_t Symbol;
    uint16_t Repetitions;
};

class TapeBlock {
public:
    enum BlockType {
        Program_header,
        Number_array_header,
        Character_array_header,
        Code_header,
        Data_block,
        Info,
        Unassigned
    };
    uint32_t StartPosition; // Start point of this block?
};

/*
from https://eax.me/scala-wav/
Смещение   Байт  Описание
------------------------------------------------------------------
0x00 (00)  4     "RIFF", сигнатура
0x04 (04)  4     размер фала в байтах минус 8
0x08 (08)  8     "WAVEfmt "
0x10 (16)  4     16 для PCM, оставшийся размер заголовка
0x14 (20)  2     1 для PCM, иначе есть какое-то сжатие
0x16 (22)  2     число каналов - 1, 2, 3...
0x18 (24)  4     частота дискретизации
0x1c (28)  4     байт на одну секунду воспроизведения
0x20 (32)  2     байт для одного сэпла включая все каналы
0x22 (34)  2     бит в сэмпле на один канал
0x24 (36)  4     "data" (id сабчанка)
0x28 (40)  4     сколько байт данных идет далее (размер сабчанка)
0x2c (44)  -     данные
*/
typedef struct wav {
    char RIFF[4];
    uint32_t f_szie; // -8
    char WAVEfmt[8];
    uint32_t h_size; // 16
    uint16_t pcm; // 1
    uint16_t ch; // 1 or 2
    uint32_t freq;
    uint32_t byte_per_second;
    uint16_t byte_per_sample;
    uint16_t bit_per_sample; // for 1 channel
    char data[4]; // id for subchunk
    uint32_t subchunk_size;
} wav_t;

class Tape {
public:

    // Tape
    static wav_t wav;
    static uint32_t wav_offset;
    static uint32_t mp3_read;
    static FIL tape;
    static FIL cswBlock;    
    static string tapeFileName;
    static int tapeFileType;
    static uint8_t tapeEarBit;
    static uint8_t tapeStatus;
    static uint8_t SaveStatus;
    static uint8_t romLoading;
    static bool tapeAutoPlay;
    static int tapeCurBlock;  
    static int tapeNumBlocks;  
    static uint32_t tapebufByteCount;
    static uint32_t tapePlayOffset;    
    static size_t tapeFileSize;
 
    static uint8_t tapePhase;    

    static std::vector<TapeBlock> TapeListing;

    static void Init();
    static void LoadTape(const string& mFile);
    // Does FAST loading work on this machine at all? That is the in-ROM `CP A` trap
    // (Z80_JLS.cpp decodeOpcodebf): the guest enters its own LD-BYTES and the block
    // is filled from the file — the tape does NOT have to be playing. Covers the
    // TC2068, whose LD-BYTES is the Sinclair routine relocated into the EX-ROM.
    // False where no such routine exists to trap (ALF, ZX81+, custom ROMs) AND
    // while tape wear is on, which needs every block to arrive as real pulses.
    static bool flashloadAvailable();
    // ...and can the AUTO-RUN be used? A SEPARATE mechanism, not a stronger one: it
    // restores a hardcoded snapshot (FileZ80::loader48/loader128/loaderTc2068) that
    // resumes inside the ROM's own LD-BYTES, i.e. it types LOAD "" for the user and
    // nothing more. It needs a ROM those snapshots were captured on, but it does NOT
    // need the trap — so it SURVIVES tape wear, and must: without it a launch mounts
    // the tape, presses Play and leaves the machine at the BASIC prompt. It does not
    // read Config::flashload alone either, because wear now turns that off (see the
    // definition).
    static bool autoRunAvailable();
    static void LoadRemembered(); // re-mount Config::tape_file after F11/boot; auto-plays if tape_autostart
    static void Eject();          // take the tape out: close, drop the listing, forget Config::tape_file
    static void Play();
    static uint32_t fastEdge();             // Enterprise fast load: skip to the next ear edge
    static void fastSkip(uint32_t t) { tapeStart -= t; }   // ... the deck moves t T on
    static void Stop(bool quiet = false);   // quiet: a guest remote pause, no toast
    static void motorOff();                 // the guest's motor: Play / Stop that keep the place inside a TZX / PZX / TAP block
    static void motorOn();
    static void Read();
    static uint64_t clockNow();             // the tape clock (3.5 MHz T-states) for Tape_*.cpp
#if PICOSPECCY_WIFI
    // Tape from a phone over Bluetooth (Tape_BT.cpp, docs/bt-tape-plan.md): while a
    // phone streams to the BtHost sink, the deck plays its edges live — the type
    // stays EMPTY like the real-sound input, so nothing takes it for a file tape.
    static bool btLive;
    static void BT_Frame();                 // once a frame (netBackgroundTick)
    static uint8_t BT_Level(uint64_t nowT); // the EAR level now (Read)
    static void BT_Stats(char* l1, int c1, char* l2, int c2, unsigned scroll);   // F8 lines
    static uint32_t BT_Blocks();            // blocks heard since the phone started
#endif
    static bool FlashLoad();
    // Block-level file access for a machine whose ROM loader has its own register
    // conventions and therefore its own trap (SAM Coupe: Sam::tapeTrap). Keeps the
    // tape-format knowledge here and the ROM semantics in the machine module.
    // flashBlockOpen: the next flash-loadable block (TAP; TZX 0x10/0x11/0x14),
    // file positioned at its first byte AFTER the flag; dataLen = the bytes left
    // in the block, checksum included. False when nothing can be flash-loaded —
    // the tape is then started for real where the ROM must read it (as FlashLoad).
    // flashBlockDone advances to the next block (wraps to block 0 at the end).
    struct FlashBlk { uint8_t flag; uint32_t dataLen; };
    static bool    flashBlockOpen(FlashBlk& b);
    static uint8_t flashBlockRead();
    static void    flashBlockDone();
    static bool    fastLoadEnabled();    // Fast load on, tape wear off, no RZX playback
    // SAM Coupe T-states (6 MHz) until the playing tape's next edge, 0 when not
    // playing / unknown (WAV, MP3). Sam::portIn's ROM edge-loop skip.
    static uint32_t samEdgeWaitT();
    static bool CerikopikFlashLoad();
    static int JJFlashLoad(); // 0=not applicable, 1=in progress, 2=done
    static bool jjScreenAnimating; // true while JJ screen animation in progress
    static bool TapePortRead();
    // A #FE read that TapePortRead's STOPPED-tape branch could never act on:
    // every auto-start it arms keys on the same PC polling 200 times and lives
    // either at 0xFE00+ (Cerikopik / JJ / a turbo loader), in the ROM's LD-EDGE
    // (0x05E3-0x05F5), or on an `IN A,(n)` edge poll (isTapeEdgePoll: 0xDB at
    // pc-2, pc >= 0x4000, followed by an edge test — edgeTestOps); the two
    // flash-load continuations are the two flags.
    // Any other read may skip the generic chain (the Next's early keyboard
    // path): a tape in the deck used to send a 28 MHz key-wait loop's ~7000
    // `IN (C)` a frame through Ports::input + this function in flash, and an
    // `IN A,(#FE) / CPL` key wait (Alien Neoplasma's intro, hw 2026-10-19,
    // IDL negative only with a tape mounted) the same way.
    // `opBefore` = the byte at pc-2, `op0`/`op1` = the bytes at pc / pc+1 (the
    // caller's memory reads, only consulted for pc >= 0x4000).
    //
    // The edge test after an `IN A,(n)`: RRA / RLCA / AND n with bit 5 or 6 /
    // BIT 6,A. Keyboard scans (XOR / CPL / AND 0x1F) do not match. One
    // definition for TapePortRead's auto-start and for stoppedReadIdle, so the
    // early path can never skip a read the auto-start would have counted.
    static inline bool edgeTestOps(uint8_t op0, uint8_t op1) {
        return op0 == 0x1F || op0 == 0x07 || (op0 == 0xE6 && (op1 & 0x60)) ||
               (op0 == 0xCB && op1 == 0x77);
    }
    static inline bool stoppedReadIdle(uint16_t pc, uint8_t opBefore, uint8_t op0, uint8_t op1) {
        if (pzxFlashCont || jjScreenAnimating) return false;
        if (pc >= 0xFE00 || (pc >= 0x05E3 && pc <= 0x05F5)) return false;
        return pc < 0x4000 || opBefore != 0xDB || !edgeTestOps(op0, op1);
    }
    static bool Save();          // the SA-BYTES trap: one block appended to /saved.tap
    static void FreeSymDefTable();

    static uint32_t CalcTapBlockPos(int block);
    static uint32_t CalcTZXBlockPos(int block);
    static uint32_t CalcPZXBlockPos(int block);
    static string tapeBlockReadData(int Blocknum);
    static string tzxBlockReadData(int Blocknum);
    static string pzxBlockReadData(int Blocknum);
    // Standalone .csw: one row for the tape browser, rewind to the first pulse,
    // and drop the decoder (LoadTape / Eject / Init).
    static string cswBlockReadData();
    static void CSW_RewindTo0();
    static void WAV_RewindTo0();     // the WAV resumes where Stop() left it; this forgets that
    static void CSW_Close();
    // Enterprise EPTE tape (Tape_EPTE.cpp): same shape as the standalone CSW.
    static bool isEpteFile(const string& path);   // the magic at offset 128
    static void EPTE_Open(const string& name, const char* data = nullptr);   // data: the file to read in place of `name`
    static bool EPTE_Play();
    static void EPTE_Step();
    static void EPTE_GetBlock();
    static void EPTE_Close();
    static void EPTE_RewindTo0();
    static string epteBlockReadData();
    static bool pzxFlashCont;         // FlashLoad partial -> real-mode continuation pending
    // TAP FlashLoad filled the ROM's share of a longer block and left the rest
    // PLAYING (TAP_ContinueFrom). The traps' "stop an auto-started tape" must keep it.
    static bool tapFlashCont;
    static void TAP_ContinueFrom(int block, uint32_t byteIdx);

    // .pss (PSTP block): where the tape is and whether it plays. A TAP/TZX/PZX
    // that was playing a plain-pulse phase resumes mid-block, at the pulse; a CSW
    // or GDB phase (their state lives in an inflated file / heap tables) restarts
    // its block from the pilot. snapLoad expects the same tape already mounted
    // (by the snapshot's tape_file) and answers false when it is not the same
    // file (type, size or block count differ) — the position is then left alone.
    static constexpr uint32_t SNAP_MAX = 192;
    static uint32_t snapSave(uint8_t* out);
    static bool     snapLoad(const uint8_t* in, uint32_t n);

private:

    static void (*GetBlock)();

    static void MP3_Open(const string& name);
    static void MP3_GetBlock();
    static void WAV_Open(const string& name);
    static void WAV_GetBlock();
    static void TAP_Open(const string& name);
    static void TAP_GetBlock();
    static void TZX_Open(const string& name);
    static void TZX_GetBlock();
    static void TZX_BlockLen(TZXBlock &blockdata);

    static void PZX_Open(const string& name);
    static void PZX_GetBlock();
    static void PZX_BlockLen(uint32_t &tag, uint32_t &size);

    static int inflateCSW(int blocknumber, long startPos, long data_length);

    static void CSW_Open(const string& name);
    static bool CSW_Play();
    static void CSW_Step();
    static void CSW_GetBlock();

    // Tape timing values
    static uint16_t tapeSyncLen;
    static uint16_t tapeSync1Len;
    static uint16_t tapeSync2Len;
    static uint16_t tapeBit0PulseLen; // lenght of pulse for bit 0
    static uint16_t tapeBit1PulseLen; // lenght of pulse for bit 1
    static uint16_t tapeBit0PulseLen2; // 2nd pulse for bit 0 (PZX asymmetric)
    static uint16_t tapeBit1PulseLen2; // 2nd pulse for bit 1 (PZX asymmetric)
    static uint16_t tapeHdrLong;  // Header sync lenght in pulses
    static uint16_t tapeHdrShort; // Data sync lenght in pulses
    static uint32_t tapeBlkPauseLen; 
    static uint8_t tapeLastByteUsedBits;
    static uint8_t tapeEndBitMask;
    static uint32_t tapeNext;

    static uint8_t tapeCurByte;
    static uint64_t tapeStart;
    static uint16_t tapeHdrPulses;
    static uint32_t tapeBlockLen;
    static uint8_t tapeBitMask;

    static uint16_t nLoops;
    static uint16_t loopStart;
    static uint32_t loop_tapeBlockLen;
    static uint32_t loop_tapebufByteCount;
    static bool loop_first;

    static uint16_t callSeq;
    static int callBlock;

    static int CSW_SampleRate;
    static int CSW_PulseLenght;    
    static uint8_t CSW_CompressionType;
    static uint32_t CSW_StoredPulses;

    // GDB vars
    static uint32_t totp;
    static uint8_t npp;
    static uint16_t asp;
    static uint32_t totd;
    static uint8_t npd;
    static uint16_t asd;
    static uint32_t curGDBSymbol;
    static uint8_t curGDBPulse;
    static uint8_t GDBsymbol;    
    static uint8_t nb; 
    static uint8_t curBit;       
    static bool GDBEnd;
    static Symdef* SymDefTable;
    static uint16_t SymDefTableSize;

    // PZX vars
    static uint16_t pzxPulseRep;      // remaining repeat count for current PULS entry
    static uint32_t pzxPulseDur;      // current pulse duration
    static uint32_t pzxPulseBlockEnd; // file offset of end of current PULS block
    static uint16_t pzxS0[PZX_MAX_PULSES]; // pulse sequence for bit 0
    static uint16_t pzxS1[PZX_MAX_PULSES]; // pulse sequence for bit 1
    static uint8_t pzxP0;             // number of pulses for bit 0
    static uint8_t pzxP1;             // number of pulses for bit 1
    static uint8_t pzxCurSymPulse;    // current pulse index within symbol
    static uint32_t pzxBitCount;      // remaining bits in DATA block
    static uint16_t pzxTailLen;       // tail pulse duration
    static uint32_t pzxDataBlockEnd;  // file offset of end of DATA block data

};


#endif
