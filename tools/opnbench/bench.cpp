// tools/opnbench: OpnFm M33 bench, synthetic load (see opnbench.sh). A TheLink-like
// load: 2 chips x 3 channels keyed, all 8 algorithms, feedback, decays, retriggers,
// per-frame TL writes; 640 samples a frame like FMGenSound. CRC of every sample.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <cstdint>
#include "speccy/devices/sound/OpnFm.h"

struct Debug { static void log(const char* fmt, ...); };
void Debug::log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); printf("\n"); }
extern "C" void* tryMalloc(size_t n) { return malloc(n); }

static uint32_t rng = 12345;
static uint32_t rnd() { rng = rng * 1103515245u + 12345u; return rng >> 16; }
static void wr(OpnFm& c, uint8_t r, uint8_t v) { c.writeAddr(r); c.writeData(v); }

static uint32_t crc = 0xFFFFFFFFu;
static void crcbuf(const int16_t* b, int n) {
    for (int i = 0; i < n; i++) {
        uint32_t v = (uint16_t)b[i];
        for (int k = 0; k < 16; k++) { uint32_t m = -((crc ^ v) & 1); crc = (crc >> 1) ^ (0xEDB88320u & m); v >>= 1; }
    }
}

static int16_t buf[640];

int main(int argc, char** argv) {
    int frames = argc > 1 ? atoi(argv[1]) : 150;
    int mode = argc > 2 ? atoi(argv[2]) : 0;
    static OpnFm a, b;
    OpnFm* chips[2] = { &a, &b };
    for (int ci = 0; ci < 2; ci++) {
        OpnFm& c = *chips[ci];
        c.setRates(TSFM_YM2203_CLOCK, 31250); c.reset();
        for (int ch = 0; ch < 3; ch++) {
            for (int op = 0; op < 4; op++) {
                wr(c, 0x30 + op*4 + ch, (rnd() & 0x70) | (1 + (rnd() & 3)));
                wr(c, 0x40 + op*4 + ch, op == 3 ? (rnd() & 7) : 0x10 + (rnd() & 0x1f));
                wr(c, 0x50 + op*4 + ch, 0xc0 | 0x1f);
                wr(c, 0x60 + op*4 + ch, 6 + (rnd() & 7));
                wr(c, 0x70 + op*4 + ch, 1 + (rnd() & 3));
                wr(c, 0x80 + op*4 + ch, ((2 + (rnd() & 3)) << 4) | (6 + (rnd() & 3)));
                wr(c, 0x90 + op*4 + ch, (mode && (rnd() & 1)) ? 0x08 | (rnd() & 7) : 0);
            }
            wr(c, 0xb0 + ch, ((3 + (rnd() % 4)) << 3) | ((ci * 3 + ch) & 7));
        }
    }
    if (mode) {
        // chip b: CSM + timer A running (channel 3 retriggers from inside gen);
        // chip a: channel 3 special mode with its own operator frequencies
        wr(b, 0x24, 0xF0); wr(b, 0x25, 0); wr(b, 0x27, 0x85);
        wr(a, 0x27, 0x40);
        for (int k = 0; k < 3; k++) { wr(a, 0xac + k, (4 << 3) | 2); wr(a, 0xa8 + k, 0x40 + k * 0x30); }
    }
    int samples = 0;
    for (int f = 0; f < frames; f++) {
        for (int ci = 0; ci < 2; ci++) {
            OpnFm& c = *chips[ci];
            for (int ch = 0; ch < 3; ch++) {
                if (((f + ch * 2 + ci) % 6) == 0) {
                    wr(c, 0x28, ch);                           // key off
                    int blk = 3 + (rnd() % 3), fn = 500 + (rnd() % 600);
                    wr(c, 0xa4 + ch, (blk << 3) | (fn >> 8)); wr(c, 0xa0 + ch, fn & 0xff);
                    wr(c, 0x28, 0xf0 | ch);                    // key on
                } else if (f % 6 == 3) {
                    wr(c, 0x4c + ch, rnd() & 7);               // carrier volume step
                }
            }
        }
        memset(buf, 0, sizeof(buf));
        a.gen(buf, 640, 0);
        b.gen(buf, 640, 0);
        crcbuf(buf, 640);
        samples += 640;
    }
    printf("OPNBENCH frames=%d samples=%d crc=%08lX ops0=%d ops1=%d\n", frames, samples,
           (unsigned long)~crc, 0, 0);
    return 0;
}
