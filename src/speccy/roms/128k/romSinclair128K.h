#ifndef ROM_SINCLAIR_128K_H
 #define ROM_SINCLAIR_128K_H
//ROM 0,1
//ROM 0 128K SINCLAIR - no longer a raw array here: rom[0] of this family is
// the PENTAGON ROM0 base (roms/pentagon/pentagon_base.c), and the stock Sinclair
// first half is gb_overlay_pentagon_sinclair_128k_0, a 101-byte run list over it
// (tools/rom_pack.py). The base had to be the Pentagon variant because TS-Conf
// reads that ROM as a raw pointer (TsConf::romPtr) and cannot see an overlay.




//ROM 1 128K SINCLAIR
#ifdef __cplusplus
extern "C" {
#endif
extern const unsigned char gb_rom_1_sinclair_128k[16384];   // romSinclair128K.c
#ifdef __cplusplus
}
#endif
#endif
