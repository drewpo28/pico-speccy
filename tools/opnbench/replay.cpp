// tools/opnbench: replays the [OPNDUMP] register files of the TheLink dragon (hw
// 2026-12-03, both chips). Keys with a boosted AR (chip0 ch3 slow), then writes the real
// AR back: chip0 ch3 sits in ATT with AR = 0, as on the hw. CRC of every sample.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <cstdint>
#include "speccy/devices/sound/OpnFm.h"
struct Debug { static void log(const char* fmt, ...); };
void Debug::log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); printf("\n"); }
extern "C" void* tryMalloc(size_t n) { return malloc(n); }
#include "thelink_dragon_regs.inc"
static void wr(OpnFm& c, uint8_t r, uint8_t v) { c.writeAddr(r); c.writeData(v); }
static uint32_t crc = 0xFFFFFFFFu;
static void crcbuf(const int16_t* b, int n) { for (int i = 0; i < n; i++) { uint32_t v = (uint16_t)b[i]; for (int k = 0; k < 16; k++) { uint32_t m = -((crc ^ v) & 1); crc = (crc >> 1) ^ (0xEDB88320u & m); v >>= 1; } } }
static int16_t buf[1024];
int main(int argc, char** argv) {
    int frames = argc > 1 ? atoi(argv[1]) : 150;
    int only = argc > 2 ? atoi(argv[2]) : -1;          // -1 both, 0/1 one chip
    static OpnFm ch[2];
    for (int c = 0; c < 2; c++) {
        const uint8_t* g = regs[c];
        ch[c].setRates(TSFM_YM2203_CLOCK, 31250); ch[c].reset();
        for (int r = 0x30; r <= 0x9f; r++) wr(ch[c], r, (r >= 0x50 && r < 0x60) ? ((c == 0 && (r & 3) == 2) ? 0x0c : (g[r] | 0x1f)) : g[r]);
        for (int r = 0xb0; r <= 0xb2; r++) wr(ch[c], r, g[r]);
        for (int k = 0; k < 3; k++) { wr(ch[c], 0xa4 + k, g[0xa4 + k]); wr(ch[c], 0xa0 + k, g[0xa0 + k]); }
        for (int k = 0; k < 3; k++) wr(ch[c], 0x28, 0xf0 | k);
        memset(buf, 0, sizeof(buf)); ch[c].gen(buf, 400, 0);     // a few samples into the attack
        for (int r = 0x50; r <= 0x5f; r++) wr(ch[c], r, g[r]);
    }
    for (int f = 0; f < frames; f++) {
        memset(buf, 0, sizeof(buf));
        for (int c = 0; c < 2; c++) if (only < 0 || only == c) ch[c].gen(buf, 640, 0);
        crcbuf(buf, 640);
    }
    printf("OPNREPLAY frames=%d only=%d crc=%08lX ops %d %d\n", frames, only, (unsigned long)~crc, 0, 0);
    return 0;
}
