// The universal image's board choice (docs/one-firmware-plan.md, step 4).
//
// board_select() runs first thing in main(), before anything reads g_board, and fills
// it from the board table (BoardDesc.c). The board comes from, in this order:
//
//   1. a choice made in the menu on the previous boot (board_choose(): parked in
//      uninitialised SRAM across the reboot, written to the board block here, where
//      the flash write is safe: boot clock, boot2 timing, no video, core1 not started);
//   2. the board block, when it was stamped (tools/board_stamp.py) or picked in the
//      menu: trusted, nothing is probed;
//   3. autodetection: the SD card answers CMD0 on exactly one board's SD pins. Run
//      on every cold boot unless (2) holds, so a Pico moved to another carrier
//      follows it; a hit different from the block is written back;
//   4. the block's autodetected board when no card answers (no card inserted);
//   5. MURM2, not saved.
//
// The board block is a whole flash sector of the image (4 KB-aligned, ours alone), so
// a runtime rewrite erases nothing else, and the stamping tool finds it by its magic
// in the UF2.
//
// Probe safety: every candidate SD pin of every board is parked as an input with the
// pull-up on before any probe, so no card is selected by a floating CS; the probe of
// one set drives its pins open-drain (low, or released to the pull-up), so a pin
// that is something else on this carrier (a PS/2 line, the PCM5122's I2C, an HDMI
// lane) is never fought. A card answers only to clocks on its own SCK while its own
// CS is low: no two sets share both (MURM2 and PICO_PC share SCK, their CS differ).
// The ZERO2 set (GPIO 30..43) and the PICO_PC2 one (24/10/11/9: the RP2350pc's chip is
// an RP2350B on the board, and GPIO24 is VBUS sense on a Pico) are probed on an
// RP2350B only, PICO_PC2 last.
//
// UVp2w (BOARD_UNIVERSAL_W) first finds the W MODULE, before the board: the radio
// answers its gSPI test register (0xFEEDBEAD) on the stock layout's pins (GP23/24/25/29:
// Pico 2 W, Pimoroni Pico Plus 2 W) or on the Waveshare RP2350B-Plus-W's (GPIO36-39).
// The module is part of the Pico, as is the flash holding the board block, so once
// found it is kept in the block (rsvd[0]) and never probed again until the block is
// cleared (a new UF2, "Autodetect" in the menu). The stock pins go first: on the
// Waveshare module GP23 is only its LED, while on a Pico Plus 2 W GPIO36-39 are
// header pins a carrier might use.
//
// NOT hw-tested (2026-12-12).

#include "BoardDesc.h"

#if defined(BOARD_UNIVERSAL) && BOARD_UNIVERSAL

#include <string.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/gpio.h"
#include "ChipPackage.h"

#ifndef PORT_VERSION
#define PORT_VERSION "dev"
#endif

// ── the board block ──────────────────────────────────────────────────────────
#define BB_MAGIC0 0x42425350u   // "PSBB"
#define BB_MAGIC1 0x6B636F6Cu   // "lock"

typedef struct {
    uint32_t magic0, magic1;
    uint8_t  id;                // BOARD_ID_*, 0xFF = never set (as built)
    uint8_t  source;            // BOARD_SRC_*
    uint8_t  rsvd[2];
    uint32_t check;             // bb_check(): a half-written block reads as unset
} board_block_t;

typedef union {
    board_block_t b;
    uint8_t sector[FLASH_SECTOR_SIZE];
} board_sector_t;

// .flashdata: the 4 KB-aligned arrays the firmware rewrites in flash, packed at the
// front of .rodata with no fill (rp2350-memmap.ld). `used`: kept by --gc-sections.
extern "C" __attribute__((aligned(FLASH_SECTOR_SIZE), used, section(".flashdata.board_block")))
const board_sector_t g_board_block = {
    { BB_MAGIC0, BB_MAGIC1, 0xFF, 0xFF, { 0xFF, 0xFF }, 0xFFFFFFFFu }
};

static uint32_t bb_check(uint8_t id, uint8_t source) {
    return (BB_MAGIC0 ^ BB_MAGIC1 ^ 0xA5A5A5A5u) + ((uint32_t)id << 8) + source;
}

// Read through a volatile pointer: the compiler would fold the const initialiser.
// The module byte (UVp2w; 0xFF elsewhere and when unknown), outside bb_check so the
// block format stays what UVp2 and tools/board_stamp.py write.
static unsigned bb_module(void) {
    const volatile board_block_t* bb = (const volatile board_block_t*)&g_board_block.b;
    if (bb->magic0 != BB_MAGIC0 || bb->magic1 != BB_MAGIC1) return 0xFF;
    return bb->rsvd[0];
}

static bool bb_read(unsigned* id, unsigned* source) {
    const volatile board_block_t* bb = (const volatile board_block_t*)&g_board_block.b;
    if (bb->magic0 != BB_MAGIC0 || bb->magic1 != BB_MAGIC1) return false;
    if (bb->check != bb_check(bb->id, bb->source)) return false;
    if (!board_table_row(bb->id)) return false;
    *id = bb->id;
    *source = bb->source;
    return true;
}

static unsigned s_module_byte = 0xFF;   // what bb_write keeps in rsvd[0]

// Cold boot only: boot clock, boot2's flash timing, nothing on core1, no video.
static void bb_write(unsigned id, unsigned source) {
    // On the stack: this runs once, at the top of main(), with the 8 KB core0 stack
    // nearly empty; .bss would keep the 272 B for the whole session.
    board_block_t blk;
    blk.magic0 = BB_MAGIC0;
    blk.magic1 = BB_MAGIC1;
    blk.id = (uint8_t)id;
    blk.source = (uint8_t)source;
    blk.rsvd[0] = (uint8_t)s_module_byte;
    blk.rsvd[1] = 0xFF;
    blk.check = bb_check(blk.id, blk.source);
    uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xFF, sizeof page);
    memcpy(page, &blk, sizeof blk);
    const uint32_t off = (uint32_t)((uintptr_t)&g_board_block - XIP_BASE);
    const uint32_t irq = save_and_disable_interrupts();
    flash_range_erase(off, FLASH_SECTOR_SIZE);
    flash_range_program(off, page, FLASH_PAGE_SIZE);
    restore_interrupts(irq);
}

// ── a menu choice, across the reboot ─────────────────────────────────────────
#define PENDING_MAGIC 0x42445043u   // "BDPC"
struct board_pending_t { uint32_t magic, id, check; };
static board_pending_t __uninitialized_ram(s_pending);

int board_choose(unsigned id) {
    if (id != BOARD_ID_NONE && !board_table_row(id)) return 0;
    s_pending.id = id;
    s_pending.check = ~(id ^ PENDING_MAGIC);
    s_pending.magic = PENDING_MAGIC;
    return 1;
}

// ── SD CMD0 probe, open-drain bit-bang ───────────────────────────────────────
static inline void od_release(uint p) { gpio_set_dir(p, GPIO_IN); }    // pull-up: 1
static inline void od_low(uint p)     { gpio_set_dir(p, GPIO_OUT); }   // out = 0
static inline void od_put(uint p, bool v) { if (v) od_release(p); else od_low(p); }

static void od_park(uint p) {
    gpio_init(p);               // SIO, input, output latch 0
    gpio_pull_up(p);
}

static void od_unpark(uint p) {
    gpio_deinit(p);
    gpio_set_pulls(p, false, true);   // the pad's reset default
}

struct sd_pins { uint8_t cs, sck, mosi, miso; };

// SPI mode 0 at ~50 kHz: the pull-up alone raises SCK, so give it 10 us a half.
static uint8_t od_xfer(const sd_pins& p, uint8_t out) {
    uint8_t in = 0;
    for (int b = 7; b >= 0; b--) {
        od_put(p.mosi, (out >> b) & 1);
        busy_wait_us(10);
        od_release(p.sck);
        busy_wait_us(10);
        in = (uint8_t)((in << 1) | (gpio_get(p.miso) ? 1 : 0));
        od_low(p.sck);
    }
    return in;
}

static bool sd_cmd0(const sd_pins& p) {
    od_release(p.cs);
    od_release(p.mosi);
    od_low(p.sck);
    for (int i = 0; i < 10; i++) od_xfer(p, 0xFF);    // >= 74 clocks, CS high
    od_low(p.cs);
    od_xfer(p, 0xFF);
    static const uint8_t cmd0[6] = { 0x40, 0, 0, 0, 0, 0x95 };
    for (int i = 0; i < 6; i++) od_xfer(p, cmd0[i]);
    uint8_t r = 0xFF;
    for (int i = 0; i < 10 && r == 0xFF; i++) r = od_xfer(p, 0xFF);
    od_release(p.cs);
    od_xfer(p, 0xFF);
    od_release(p.sck);
    return r == 0x01;
}

static bool board_usable(const board_desc_t* b) {
    // PICO_PC2 carries an RP2350B: never probe its set on an A chip
    if (b->id == BOARD_ID_PICO_PC2 && chip_is_rp2350a()) return false;
    // GPIO 30..47 are not bonded out on an RP2350A
    const unsigned top = chip_is_rp2350a() ? 30 : 48;
    return b->sd_cs < top && b->sd_sck < top && b->sd_mosi < top && b->sd_miso < top;
}

static unsigned board_detect(unsigned first) {
    static const uint8_t order[] = {
        BOARD_ID_MURM2, BOARD_ID_PICO_PC, BOARD_ID_MURM1, BOARD_ID_PICO_DV, BOARD_ID_ZERO2,
        BOARD_ID_PICO_PC2, BOARD_ID_FRUIT_JAM
    };
    uint64_t parked = 0;
    for (unsigned i = 0; i < sizeof order; i++) {
        const board_desc_t* b = board_table_row(order[i]);
        if (!b || !board_usable(b)) continue;
        const uint8_t pins[4] = { b->sd_cs, b->sd_sck, b->sd_mosi, b->sd_miso };
        for (unsigned k = 0; k < 4; k++)
            if (!(parked & (1ull << pins[k]))) { od_park(pins[k]); parked |= 1ull << pins[k]; }
    }
    busy_wait_ms(2);   // the pull-ups settle; a card fresh off power-up wants ~1 ms
    unsigned found = BOARD_ID_NONE;
    for (int pass = -1; pass < (int)sizeof order && found == BOARD_ID_NONE; pass++) {
        const unsigned id = pass < 0 ? first : order[pass];
        if (id == BOARD_ID_NONE || (pass >= 0 && id == first)) continue;
        const board_desc_t* b = board_table_row(id);
        if (!b || !board_usable(b)) continue;
        const sd_pins p = { b->sd_cs, b->sd_sck, b->sd_mosi, b->sd_miso };
        // a card can ignore the first CMD0 after power-up: two tries
        if (sd_cmd0(p) || sd_cmd0(p)) found = id;
    }
    // A parked pin that is some board's butter PSRAM CS1 candidate (GP19: PICO_DV's SD
    // MISO, the m1 chip's CE#) keeps its pull-UP. Parking raised CE#, which is what
    // makes the chip ready; the pad's reset pull-down then selects it, and the next
    // flash read (0xEB) is a Fast Quad Read to the PSRAM too: both drive the bus and the
    // boot dies before the LED blinks (hw 2026-12-17, a client's m1p2 with the chip on
    // GP19 and no pull-up on CE#; a per-board image never raises CE# before psram_init).
    uint64_t cs1 = 0;
    for (unsigned id = 1; id < BOARD_ID_COUNT; id++) {
        const board_desc_t* b = board_table_row(id);
        if (!b) continue;
        for (unsigned k = 0; k < sizeof b->butter_psram_pins && b->butter_psram_pins[k] != 0xFF; k++)
            if (b->butter_psram_pins[k] < 48) cs1 |= 1ull << b->butter_psram_pins[k];
    }
    for (unsigned g = 0; g < 48; g++) {
        if (!(parked & (1ull << g))) continue;
        if (cs1 & (1ull << g)) gpio_deinit(g);   // the pull-up stays: CE# high
        else od_unpark(g);
    }
    return found;
}

#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
// ── which W module: the CYW43439's gSPI test register ───────────────────────
// After WL_REG_ON rises the chip boots in 16-bit word mode and answers a read of F0
// register 0x14 with 0xFEEDBEAD (the SDK's read_reg_u32_swap: the command goes out
// low half first, the reply comes back the same way). Bit-banged slowly on plain GPIO:
// data out while the clock is low, the chip drives on the falling edge, we sample just
// before the next rising one (and once more while high, in case it is the other edge).
struct radio_pins { uint8_t on, data, cs, clk; };

// Diagnostics for Hardware Info: the last raw reply of each pin set and how the module
// was chosen (board_module_info()).
static uint32_t s_probe_lo, s_probe_hi;
static uint32_t s_raw[2][2];            // [W, WS][lo, hi]
static uint8_t  s_tries[2];             // reads made; 0 = not probed
static uint8_t  s_how = 0;              // MOD_HOW_*
#define MOD_HOW_DEFAULT 0               // nothing answered: stock, not saved
#define MOD_HOW_SAVED   1               // from the board block
#define MOD_HOW_PROBED  2               // the radio answered this boot
#define MOD_HOW_MENU    3               // picked in the menu

static uint32_t rot16(uint32_t v) { return (v << 16) | (v >> 16); }

static bool radio_feedbead(const radio_pins& p) {
    const uint32_t cmd = (1u << 30) | (0x14u << 11) | 4u;    // read, incr, F0, 0x14, 4 B
    const uint32_t out = rot16(cmd);
    gpio_put(p.cs, 0);
    busy_wait_us(2);
    gpio_set_dir(p.data, GPIO_OUT);
    for (int b = 31; b >= 0; b--) {
        gpio_put(p.data, (out >> b) & 1);
        busy_wait_us(2);
        gpio_put(p.clk, 1);
        busy_wait_us(2);
        gpio_put(p.clk, 0);
    }
    gpio_set_dir(p.data, GPIO_IN);
    uint32_t lo = 0, hi = 0;
    for (int b = 0; b < 32; b++) {
        busy_wait_us(2);
        lo = (lo << 1) | (gpio_get(p.data) ? 1u : 0u);
        gpio_put(p.clk, 1);
        busy_wait_us(2);
        hi = (hi << 1) | (gpio_get(p.data) ? 1u : 0u);
        gpio_put(p.clk, 0);
    }
    gpio_put(p.cs, 1);
    busy_wait_us(2);
    s_probe_lo = lo;
    s_probe_hi = hi;
    const uint32_t want = 0xFEEDBEADu;
    return rot16(lo) == want || rot16(hi) == want || lo == want || hi == want;
}

static bool radio_probe(const radio_pins& p, unsigned set) {
    const uint8_t pins[4] = { p.on, p.data, p.cs, p.clk };
    for (unsigned k = 0; k < 4; k++) {
        gpio_init(pins[k]);
        gpio_set_dir(pins[k], GPIO_OUT);
    }
    gpio_put(p.cs, 1);
    gpio_put(p.clk, 0);
    gpio_put(p.data, 0);
    gpio_set_pulls(p.data, false, true);   // as the SDK's bus driver: pull-down on DATA
    gpio_put(p.on, 0);
    busy_wait_ms(20);
    gpio_put(p.on, 1);
    // The SDK waits 250 ms and then polls; poll from 50 ms on and stop at the answer.
    busy_wait_ms(50);
    bool ok = false;
    int t = 0;
    for (; t < 60 && !ok; t++) {           // up to ~0.7 s after power-on
        ok = radio_feedbead(p);
        if (!ok) busy_wait_ms(10);
    }
    s_raw[set][0] = s_probe_lo;
    s_raw[set][1] = s_probe_hi;
    s_tries[set] = (uint8_t)t;
    gpio_put(p.on, 0);                     // radio off again: cyw43_arch_init resets it
    for (unsigned k = 0; k < 4; k++) {
        gpio_deinit(pins[k]);
        gpio_set_pulls(pins[k], false, true);
    }
    return ok;
}

static unsigned module_detect(void) {
    static const radio_pins w  = { 23, 24, 25, 29 };
    static const radio_pins ws = { 36, 37, 38, 39 };
    if (radio_probe(w, 0)) return BOARD_MODULE_W;
    if (!chip_is_rp2350a() && radio_probe(ws, 1)) return BOARD_MODULE_WS;
    return 0xFF;
}

// A module picked in the menu, across the reboot (as board_choose()).
#define PENDING_MOD_MAGIC 0x4D445043u   // "CPDM"
static board_pending_t __uninitialized_ram(s_pending_mod);

int board_choose_module(unsigned m) {
    if (m != BOARD_MODULE_W && m != BOARD_MODULE_WS && m != 0xFF) return 0;
    s_pending_mod.id = m;
    s_pending_mod.check = ~(m ^ PENDING_MOD_MAGIC);
    s_pending_mod.magic = PENDING_MOD_MAGIC;
    return 1;
}

unsigned board_module_source(void) { return s_how; }

void board_module_info(char* buf, unsigned size) {
    static const char* const how[] = { "default", "saved", "radio probe", "menu" };
    int n = snprintf(buf, size, "%s (%s)", board_module() == BOARD_MODULE_WS ? "Waveshare" : "stock W",
                     how[s_how & 3]);
    for (unsigned k = 0; k < 2 && n > 0 && (unsigned)n < size; k++)
        if (s_tries[k])
            n += snprintf(buf + n, size - n, "\n Radio probe %-2s : %08lX/%08lX x%u", k ? "WS" : "W",
                          (unsigned long)s_raw[k][0], (unsigned long)s_raw[k][1], (unsigned)s_tries[k]);
}
#endif

// ── config paths with the board's own tag (FileUtils.h) ──────────────────────
#define CFG_ROOT "/.config/pico-speccy"
static char s_dir_board[64], s_storage_nvs[80], s_dir_anyver[48], s_dir_profiles[64];

static void board_build_paths(void) {
    const char* tag = board_tag(g_board.id);
    snprintf(s_dir_board, sizeof s_dir_board, CFG_ROOT "/%s/%s", PORT_VERSION, tag);
    snprintf(s_storage_nvs, sizeof s_storage_nvs, "%s/storage.nvs", s_dir_board);
    snprintf(s_dir_anyver, sizeof s_dir_anyver, CFG_ROOT "/%s", tag);
    snprintf(s_dir_profiles, sizeof s_dir_profiles, "%s/profiles", s_dir_anyver);
}

const char* board_cfg_dir_board(void)        { return s_dir_board; }
const char* board_cfg_storage_nvs(void)      { return s_storage_nvs; }
const char* board_cfg_dir_board_anyver(void) { return s_dir_anyver; }
const char* board_cfg_dir_profiles(void)     { return s_dir_profiles; }

// ── the choice ───────────────────────────────────────────────────────────────
static unsigned s_source = BOARD_SRC_NONE;
unsigned board_source(void) { return s_source; }

void board_select(int warm) {
    unsigned id = BOARD_ID_NONE, src = BOARD_SRC_NONE;
#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
    // The module first: it picks the row table every board_table_row() below reads.
    // Unknown and no radio answering: the stock layout, not saved (probed next boot).
    {
        unsigned m = bb_module();
        bool write = false;
        s_how = (m == BOARD_MODULE_W || m == BOARD_MODULE_WS) ? MOD_HOW_SAVED : MOD_HOW_DEFAULT;
        if (!warm && s_pending_mod.magic == PENDING_MOD_MAGIC &&
            s_pending_mod.check == ~(s_pending_mod.id ^ PENDING_MOD_MAGIC)) {
            m = s_pending_mod.id;              // W, WS, or 0xFF = probe again
            s_how = MOD_HOW_MENU;
            write = true;
        }
        s_pending_mod.magic = 0;
        if (m != BOARD_MODULE_W && m != BOARD_MODULE_WS && !warm) {
            m = module_detect();
            s_how = (m != 0xFF) ? MOD_HOW_PROBED : MOD_HOW_DEFAULT;
            write = write || m != 0xFF;
        }
        if (write) {
            {
                s_module_byte = m;
                unsigned bid = BOARD_ID_NONE, bsrc = BOARD_SRC_NONE;
                if (!bb_read(&bid, &bsrc)) { bid = BOARD_ID_NONE; bsrc = BOARD_SRC_NONE; }
                bb_write(bid, bsrc);       // keep the board part as it was
            }
        }
        if (m == BOARD_MODULE_W || m == BOARD_MODULE_WS) s_module_byte = m;
        board_set_module(m == BOARD_MODULE_WS ? BOARD_MODULE_WS : BOARD_MODULE_W);
    }
#endif
    const bool have = bb_read(&id, &src);
    if (!have) { id = BOARD_ID_NONE; src = BOARD_SRC_NONE; }

    // 1. a menu choice from the last session (the reboot after it is never warm)
    if (!warm && s_pending.magic == PENDING_MAGIC && s_pending.check == ~(s_pending.id ^ PENDING_MAGIC)) {
        const unsigned want = s_pending.id;
        s_pending.magic = 0;
        if (want == BOARD_ID_NONE) {           // "autodetect": forget the block
            s_module_byte = 0xFF;              // ...the module too: probed next boot
            if (have || bb_module() != 0xFF) bb_write(BOARD_ID_NONE, BOARD_SRC_NONE);
            id = BOARD_ID_NONE; src = BOARD_SRC_NONE;
        } else if (board_table_row(want)) {
            if (!have || id != want || src != BOARD_SRC_MENU) bb_write(want, BOARD_SRC_MENU);
            id = want; src = BOARD_SRC_MENU;
        }
    }
    s_pending.magic = 0;

    // 2. stamped / picked: trusted. A warm restart keeps whatever the block says.
    if (id != BOARD_ID_NONE && (src == BOARD_SRC_STAMP || src == BOARD_SRC_MENU || warm)) {
        board_apply(id);
        s_source = src;
    } else if (warm) {
        board_apply(BOARD_ID_MURM2);           // 5., as the cold boot before it
        s_source = BOARD_SRC_NONE;
    } else {
        // 3. autodetect, the saved board first
        const unsigned found = board_detect(id);
        if (found != BOARD_ID_NONE) {
            if (found != id || src != BOARD_SRC_DETECT) bb_write(found, BOARD_SRC_DETECT);
            board_apply(found);
            s_source = BOARD_SRC_DETECT;
        } else if (id != BOARD_ID_NONE) {      // 4. no card: the last detected board
            board_apply(id);
            s_source = src;
        } else {                               // 5.
            board_apply(BOARD_ID_MURM2);
            s_source = BOARD_SRC_NONE;
        }
    }
    board_build_paths();
}

#endif // BOARD_UNIVERSAL
