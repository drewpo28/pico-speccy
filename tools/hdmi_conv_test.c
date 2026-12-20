// Host model of the counted PIO address converter (src/drivers/hdmi/hdmi_conv_prog.h).
//
//   gcc -O2 -Wall -Wextra -Isrc/drivers/hdmi -o /tmp/hdmi_conv_test tools/hdmi_conv_test.c
//   /tmp/hdmi_conv_test
//
// A small PIO interpreter (pull / out x / in / push / jmp, shift-right ISR and OSR as
// hdmi_init configures them) runs the very instruction arrays the firmware loads. The
// TX side is fed like the DMA feeds it: one BYTE per word, replicated four times.
// For every PIO line geometry of the mode table (2-px and x3) it builds an active and
// a blanking line with hdmi_cv_layout(), plays several lines back to back and checks:
//   - exactly `line` addresses come out per line, never one more or less (a wrong
//     count would slide every following line);
//   - every control byte resolves in the control page at its own slot, every pixel
//     byte in a palette page at its own slot;
//   - 2-px: pixel bytes alternate HDMI_CV2_EVEN_PAGE / ODD_PAGE from the first one,
//     and with the page instruction patched (DS80 row palette) all of them read the
//     one page;
//   - x3: the phase bit of every address is hdmi_cv_phase() of its record, and the
//     first record's phases are the same on active and blanking lines;
//   - both line kinds are `len` stream bytes; the programs fit beside the 10-
//     instruction TMDS program.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hdmi_conv_prog.h"

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (++fails <= 40) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

// ---- PIO interpreter -----------------------------------------------------------
typedef struct {
    uint16_t prog[32];
    int len;
    uint32_t x, y, isr, osr;
    int pc;
    const uint8_t *tx; size_t tx_n, tx_i;      // the byte stream
    uint32_t *rx; size_t rx_n, rx_cap;         // pushed addresses
    int stalled;                               // pull with nothing left
} pio_t;

static uint32_t src_val(const pio_t *p, int s) {
    switch (s) {
    case 1: return p->x;
    case 2: return p->y;
    case 3: return 0;
    case 6: return p->isr;
    case 7: return p->osr;
    }
    fprintf(stderr, "model: unsupported IN source %d\n", s); exit(2);
}
static void step(pio_t *p) {
    const uint16_t in = p->prog[p->pc];
    const int op = in >> 13, a5 = in & 31;
    int next = (p->pc + 1 == p->len) ? 0 : p->pc + 1;          // .wrap = last, target 0
    switch (op) {
    case 0: {                                                   // jmp
        const int cond = (in >> 5) & 7;
        int take;
        if (cond == 0) take = 1;
        else if (cond == 1) take = (p->x == 0);
        else if (cond == 2) { take = (p->x != 0); p->x--; }
        else { fprintf(stderr, "model: unsupported JMP condition %d\n", cond); exit(2); }
        if (take) next = a5;
        break; }
    case 2: {                                                   // in
        const int n = a5 ? a5 : 32;
        const uint32_t v = src_val(p, (in >> 5) & 7);
        p->isr = n == 32 ? v : (p->isr >> n) | ((v & ((1u << n) - 1)) << (32 - n));
        break; }
    case 3: {                                                   // out
        const int n = a5 ? a5 : 32, d = (in >> 5) & 7;
        const uint32_t v = n == 32 ? p->osr : (p->osr & ((1u << n) - 1));
        p->osr = n == 32 ? 0 : p->osr >> n;
        if (d == 1) p->x = v;
        else { fprintf(stderr, "model: unsupported OUT destination %d\n", d); exit(2); }
        break; }
    case 4:                                                     // push / pull
        if (in & 0x80) {
            if (p->tx_i >= p->tx_n) { p->stalled = 1; return; }
            p->osr = p->tx[p->tx_i++] * 0x01010101u;
        } else {
            if (p->rx_n >= p->rx_cap) { fprintf(stderr, "model: rx overflow\n"); exit(2); }
            p->rx[p->rx_n++] = p->isr;
            p->isr = 0;
        }
        break;
    case 5: {                                                   // mov osr, [~|::]src
        uint32_t v = src_val(p, in & 7);
        const int mop = (in >> 3) & 3;
        if (((in >> 5) & 7) != 7 || mop == 3) { fprintf(stderr, "model: unsupported MOV %04x\n", in); exit(2); }
        if (mop == 1) v = ~v;
        else if (mop == 2) { uint32_t r = 0; for (int b = 0; b < 32; b++) if (v & (1u << b)) r |= 1u << (31 - b); v = r; }
        p->osr = v;
        break; }
    default:
        fprintf(stderr, "model: unsupported opcode %04x at %d\n", in, p->pc); exit(2);
    }
    p->pc = next;
}
static void run(pio_t *p) { while (!p->stalled) step(p); }

// ---- geometries ----------------------------------------------------------------
// 2-px: every PIO mode of video_mode_table.h (line, hs, bp, screen width).
typedef struct { const char *name; int line, hs, bp, sw; } geom2_t;
static const geom2_t geom2[] = {
    { "640x480",            400, 48, 24, 320 },
    { "720x576",            416, 32, 18, 360 },
    { "720x576 @60",        400, 16, 16, 360 },
    { "640x480 @540",       428, 48, 48, 320 },
    { "720x576 @540",       432, 32, 34, 360 },
    { "1024x768 x4 @540",   576, 32, 24, 512 },
    { "1024x768 x4 @504",   640, 48, 72, 512 },
    { "800x600 x2 @378",    504, 36, 46, 400 },
    { "800x600 x2 @504",    528, 64, 44, 400 },
    { "800x600 x2 @540",    576, 64, 44, 400 },
    { "640x480 @630",       500, 60, 80, 320 },
    { "720x576 @630",       520, 64, 80, 360 },
    { "720x480 @630",       500, 40, 80, 360 },
};
// x3: hdmi_x3_layouts (line, hs, bp, act, rem) in 3-px bytes.
typedef struct { int line, hs, bp, act, rem; } geom3_t;
static const geom3_t geom3[] = {
    { 384, 22, 16, 341, 1 }, { 426, 32, 46, 341, 1 }, { 336, 24, 31, 266, 2 },
    { 352, 32, 31, 266, 2 }, { 384, 32, 31, 266, 2 }, { 448, 16,  4, 426, 2 },
    { 480, 22, 10, 426, 2 }, { 538, 24, 20, 480, 0 }, { 576, 42, 46, 480, 0 },
    { 572, 42, 38, 480, 0 }, { 534, 24, 20, 480, 0 },
};

#define MAXS 1024
// What a stream byte is: a header (no address), or the byte at line position `pos`.
typedef struct { int hdr, pos, ctl, rec_n, rec_i; } what_t;

// Fill a line: byte value = f(pos), headers from the layout. Returns stream length.
static int build(const hdmi_cv_layout_t *L, int active, uint8_t *s, what_t *w, int x3) {
    const int n = active ? L->na : L->nb;
    const uint16_t *pos = active ? L->apos : L->bpos;
    const uint8_t *val = active ? L->aval : L->bval;
    int isheader[MAXS] = { 0 };
    for (int k = 0; k < n; k++) { s[pos[k]] = val[k]; isheader[pos[k]] = 1; }
    int p = 0, o = 0, rec = 0;      // rec: index of the record (0 = control, 1 = pixel, ...)
    while (o < L->len) {
        CHECK(isheader[o], "stream offset %d is not a header", o);
        const int isctl = !(rec & 1);
        const unsigned b = s[o];
        const unsigned cnt = isctl ? b + 1u : (b ? (b | ((b & 1u) << 8)) + 1u : 0u);
        w[o].hdr = 1; o++;
        for (unsigned i = 0; i < cnt; i++, o++, p++) {
            CHECK(!isheader[o], "header inside a record at %d", o);
            // distinct values
            const uint8_t v = isctl ? (uint8_t)((p * 7 + 3) % (x3 ? HDMI_CV_NCTL : HDMI_CV_NCTL2))
                                    : (uint8_t)(p * 13 + 5);
            s[o] = v;
            w[o].hdr = 0; w[o].pos = p; w[o].ctl = isctl; w[o].rec_n = (int)cnt; w[o].rec_i = (int)i;
        }
        rec++;
    }
    CHECK(!(rec & 1), "a line must end after a pixel record (even record count), got %d", rec);
    CHECK(p == L->line, "line bytes %d != %d", p, L->line);
    CHECK(o == L->len, "stream bytes %d != %d", o, L->len);
    return o;
}

static const uint16_t prog2[] = HDMI_CV2_INSTRUCTIONS;
static const uint16_t prog3[] = HDMI_CV3_INSTRUCTIONS;

static void test2(const geom2_t *g, uint16_t page_instr, int want_page) {
    hdmi_cv_layout_t L;
    const int ok = hdmi_cv_layout(&L, (unsigned)g->line, (unsigned)(g->hs + g->bp), (unsigned)g->sw);
    CHECK(ok, "%s: no layout", g->name);
    if (!ok) return;
    CHECK(L.pix == g->hs + g->bp + 2, "%s: pixel offset %d", g->name, L.pix);
    CHECK(((L.pix - 2) & 3) == ((g->hs + g->bp) & 3), "%s: pixel alignment moved", g->name);
    // active, blank, blank, active, active: every transition
    static const int seq[] = { 1, 0, 0, 1, 1 };
    static uint8_t s[5 * MAXS]; static what_t w[5 * MAXS]; static uint32_t rx[5 * MAXS];
    int n = 0;
    for (unsigned k = 0; k < 5; k++) n += build(&L, seq[k], s + n, w + n, 0);
    CHECK(n == 5 * L.len, "%s: stream %d", g->name, n);
    pio_t p; memset(&p, 0, sizeof p);
    memcpy(p.prog, prog2, sizeof prog2); p.len = HDMI_CV2_LEN;
    p.prog[HDMI_CV2_PAGE_AT] = page_instr;
    p.y = 0x20020000u >> 17; p.x = 0xdeadbeef;
    p.tx = s; p.tx_n = (size_t)n; p.rx = rx; p.rx_cap = 5 * MAXS;
    run(&p);
    CHECK(p.pc == 0, "%s: stream ended at pc %d, not at a line boundary", g->name, p.pc);
    CHECK(p.rx_n == 5u * (unsigned)g->line, "%s: %zu addresses, want %d", g->name, p.rx_n, 5 * g->line);
    size_t r = 0;
    for (int o = 0; o < n && r < p.rx_n; o++) {
        if (w[o].hdr) continue;
        const uint32_t a = rx[r++];
        int page;
        if (w[o].ctl) page = HDMI_CV2_CTL_PAGE;
        else if (want_page >= 0) page = want_page;
        else page = (w[o].rec_i & 1) ? HDMI_CV2_ODD_PAGE : HDMI_CV2_EVEN_PAGE;
        const uint32_t want = 0x20020000u | ((uint32_t)page << 12) | ((uint32_t)s[o] << 4);
        CHECK(a == want, "%s: stream %d (line pos %d, %s): %08x, want %08x", g->name, o, w[o].pos,
              w[o].ctl ? "ctl" : "pix", a, want);
        if (!w[o].ctl) CHECK(w[o].pos >= g->hs + g->bp && w[o].pos < g->hs + g->bp + g->sw,
                             "%s: pixel record covers line pos %d", g->name, w[o].pos);
    }
}

static void test3(const geom3_t *g, int gi, uint32_t block, uint32_t control, uint16_t page_instr, int set) {
    // An odd pixel record above 255 cannot be counted: its last byte becomes a control
    // one (HDMI_CV_X3_FILL), as the driver does.
    int pixn = g->act;
    if (!hdmi_cv_pix_ok((unsigned)pixn)) pixn--;
    hdmi_cv_layout_t L;
    const int ok = hdmi_cv_layout(&L, (unsigned)g->line, (unsigned)(g->hs + g->bp), (unsigned)pixn);
    CHECK(ok, "x3 #%d: no layout", gi);
    if (!ok) return;
    CHECK(((L.pix - 2) & 3) == ((g->hs + g->bp) & 3), "x3 #%d: pixel alignment moved", gi);
    static const int seq[] = { 1, 0, 0, 1, 1 };
    static uint8_t s[5 * MAXS]; static what_t w[5 * MAXS]; static uint32_t rx[5 * MAXS];
    int n = 0;
    for (unsigned k = 0; k < 5; k++) n += build(&L, seq[k], s + n, w + n, 1);
    pio_t p; memset(&p, 0, sizeof p);
    memcpy(p.prog, prog3, sizeof prog3); p.len = HDMI_CV3_LEN;
    p.prog[HDMI_CV3_PAGE_AT] = page_instr;
    p.y = hdmi_cv3_y(block, control); p.x = 0x12345678;
    p.tx = s; p.tx_n = (size_t)n; p.rx = rx; p.rx_cap = 5 * MAXS;
    run(&p);
    CHECK(p.pc == 0, "x3 #%d: stream ended at pc %d", gi, p.pc);
    CHECK(p.rx_n == 5u * (unsigned)g->line, "x3 #%d: %zu addresses, want %d", gi, p.rx_n, 5 * g->line);
    size_t r = 0;
    for (int o = 0; o < n && r < p.rx_n; o++) {
        if (w[o].hdr) continue;
        const uint32_t a = rx[r++];
        const unsigned ph = hdmi_cv_phase((unsigned)w[o].rec_n, (unsigned)w[o].rec_i);
        const uint32_t want = (w[o].ctl ? control : block + 0x2000u * (unsigned)set) | ((uint32_t)s[o] << 5) | (ph << 3);
        CHECK(a == want, "x3 #%d: stream %d (line pos %d, %s): %08x, want %08x", gi, o, w[o].pos,
              w[o].ctl ? "ctl" : "pix", a, want);
        // the first record (island, hsync, video preamble) has one phase per position
        // whatever the line kind
        if (w[o].ctl && w[o].pos < g->hs + g->bp)
            CHECK(ph == (unsigned)((g->hs + g->bp - 1 - w[o].pos) & 1), "x3 #%d: first-record phase at %d", gi, w[o].pos);
    }
}

int main(void) {
    CHECK(sizeof prog2 / sizeof prog2[0] == HDMI_CV2_LEN, "2-px program length");
    CHECK(sizeof prog3 / sizeof prog3[0] == HDMI_CV3_LEN, "x3 program length");
    CHECK(HDMI_CV2_LEN + 10 <= 32 && HDMI_CV3_LEN + 10 <= 32, "converter + TMDS program must fit one PIO block");
    CHECK(prog2[HDMI_CV2_PAGE_AT] == HDMI_CV_IN_X1, "page instruction moved");
    CHECK(HDMI_CV_NCTL2 * 16 <= 4096 - 2 * 4 * ((640 + HDMI_CV_MAXH + 3 + 2) / 4 + 1),
          "control slots and two line buffers must share page 2");
    // counts
    for (unsigned n = 0; n <= 600; n++) {
        if (!hdmi_cv_pix_ok(n)) continue;
        const unsigned b = hdmi_cv_pix_count(n);
        const unsigned x = b | ((b & 1u) << 8);
        CHECK((n == 0 && x == 0) || (n && x + 1 == n), "pixel count %u -> byte %u -> %u", n, b, x + 1);
    }
    for (size_t i = 0; i < sizeof geom2 / sizeof geom2[0]; i++) {
        test2(&geom2[i], HDMI_CV_IN_X1, -1);        // grille
        test2(&geom2[i], HDMI_CV_IN_NULL1, 0);      // row palette: page 0
        test2(&geom2[i], HDMI_CV_IN_Y1, 1);         // row palette: page 1
    }
    for (size_t i = 0; i < sizeof geom3 / sizeof geom3[0]; i++)
        for (uint32_t block = 0x20000000u; block < 0x20080000u; block += 0x4000u)
            for (int sets = 1; sets <= 2; sets++)
                for (int set = 0; set < sets; set++)
                    test3(&geom3[i], (int)i, block, block + 0x2000u * (unsigned)sets,
                          (uint16_t)(set ? HDMI_CV_IN_OSR1 : HDMI_CV_IN_NULL1), set);
    CHECK(prog3[HDMI_CV3_PAGE_AT] == HDMI_CV_IN_NULL1, "x3 page instruction moved");
    printf("%s: %d checks, %d failed\n", fails ? "FAILED" : "ok", checks, fails);
    return fails ? 1 : 0;
}
