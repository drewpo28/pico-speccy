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
// The ZERO2 set (GPIO 30..43) is probed on an RP2350B only.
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
static bool bb_read(unsigned* id, unsigned* source) {
    const volatile board_block_t* bb = (const volatile board_block_t*)&g_board_block.b;
    if (bb->magic0 != BB_MAGIC0 || bb->magic1 != BB_MAGIC1) return false;
    if (bb->check != bb_check(bb->id, bb->source)) return false;
    if (!board_table_row(bb->id)) return false;
    *id = bb->id;
    *source = bb->source;
    return true;
}

// Cold boot only: boot clock, boot2's flash timing, nothing on core1, no video.
static void bb_write(unsigned id, unsigned source) {
    // On the stack: this runs once, at the top of main(), with the 8 KB core0 stack
    // nearly empty; .bss would keep the 272 B for the whole session.
    board_block_t blk;
    blk.magic0 = BB_MAGIC0;
    blk.magic1 = BB_MAGIC1;
    blk.id = (uint8_t)id;
    blk.source = (uint8_t)source;
    blk.rsvd[0] = blk.rsvd[1] = 0xFF;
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
    // GPIO 30..47 are not bonded out on an RP2350A
    const unsigned top = chip_is_rp2350a() ? 30 : 48;
    return b->sd_cs < top && b->sd_sck < top && b->sd_mosi < top && b->sd_miso < top;
}

static unsigned board_detect(unsigned first) {
    static const uint8_t order[] = {
        BOARD_ID_MURM2, BOARD_ID_PICO_PC, BOARD_ID_MURM1, BOARD_ID_PICO_DV, BOARD_ID_ZERO2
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
    for (unsigned g = 0; g < 48; g++)
        if (parked & (1ull << g)) od_unpark(g);
    return found;
}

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
    const bool have = bb_read(&id, &src);
    if (!have) { id = BOARD_ID_NONE; src = BOARD_SRC_NONE; }

    // 1. a menu choice from the last session (the reboot after it is never warm)
    if (!warm && s_pending.magic == PENDING_MAGIC && s_pending.check == ~(s_pending.id ^ PENDING_MAGIC)) {
        const unsigned want = s_pending.id;
        s_pending.magic = 0;
        if (want == BOARD_ID_NONE) {           // "autodetect": forget the block
            if (have) bb_write(BOARD_ID_NONE, BOARD_SRC_NONE);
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
