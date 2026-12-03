
#include "GS.h"
#include "GS_ROM.h"
#include "NGS_ROM.h"
#include "NgsSd.h"
#include "NgsMp3.h"
#include "app/Config.h"
#include "app/Debug.h"
#include "app/FlashRoms.h"      // romsUsable(): NGS_ROM.c is in the tradeable .psramroms
#include "ui/LEDIndicators.h"

extern "C" {
#include "redcode/Z80_redcode.h"
}

#include "pico.h"
#include "pico/time.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"   // clock_get_hz for the PERF line's config self-id
#include <string.h>
#include "app/CodeOverlay.h"   // GS_OVL_BSS / NGS_OVL_CODE / NGS_OVL_BSS
#include "app/TryAlloc.h"      // tryMalloc: the NeoGS SRAM page cache
#include "speccy/video/Video.h"         // VIDEO::tsC1GsForget (our card reboot done)
extern size_t getFreeHeap(void);

// Atomic byte OR/AND via GCC __atomic builtins — compile to LDREXB/STREXB on
// ARM Cortex-M33, which is safe across both RP2350 cores sharing the AHB bus.
// reg_status is shared between core0 (host) and core1 (GS-Z80 emulation);
// plain |= / &= are non-atomic RMW and can silently lose bits under concurrent access.
static inline void gs_status_or(volatile uint8_t* p, uint8_t bits) {
    __atomic_fetch_or(p, bits, __ATOMIC_SEQ_CST);
}
static inline void gs_status_and(volatile uint8_t* p, uint8_t mask) {
    __atomic_fetch_and(p, mask, __ATOMIC_SEQ_CST);
}

// Card->host data mailbox, NeoGS only. {full flag, byte} live in ONE word so
// the host can claim a byte with a single exchange.
//
// The individual status bits were always atomic, but read-then-clear is two
// operations and the two Z80s run on two cores. GET_RZN sends a 16-bit reply as
// OUT(03) H / WDN / OUT(03) L, and WDN gives up after only 256 polls (~0.3 ms
// of GS time). Load core0 enough that the ZX Z80 is late and this happens:
//   card: OUT(03) H, D7=1
//   host: reads reg_data_gs -> H          (has not cleared D7 yet)
//   card: WDN times out, OUT(03) L, D7=1
//   host: ...now clears D7 — wiping the flag that belonged to L
// The host then waits in WN for a byte that is already sitting in the latch,
// forever (hw 2026-08-06: NPL wedged at zxpc=8B85 st=00 on FGETVTS, with the
// card healthy and looping in its own OPROS). Claiming the byte by exchange
// closes the window: a byte stored after our exchange keeps its flag, and one
// stored before it is simply the newer latch value, which is what the hardware
// would have too.
// Card->host data path, NeoGS only: a short QUEUE, not the hardware's single
// latch — on purpose.
//
// Real #B3 is one byte and a second write overwrites the first; the firmware
// avoids that by waiting for the host to read (GET_RZN: OUT(03) H / WDN /
// OUT(03) L, and OUTDATA likewise for the 6-byte clock). WDN gives up after 256
// polls, ~0.33 ms of GS time, which on real hardware is an eternity because
// both CPUs run continuously.
//
// Here they do not. The GS-Z80 runs nonstop on core1 while the ZX-Z80 only
// advances when core0 is executing a frame — during the pacing wait, SD service
// or an MP3 frame decode it is stopped for MILLISECONDS. So WDN times out, the
// card writes the low byte over the high one, and the host takes the wrong
// value and then waits forever for a byte that no longer exists. Captured
// exactly (hw 2026-08-06): "W20/00 W00/80 R00/80" — both bytes written, one
// read, the reply half lost, NPL wedged in WN on FGETVTS.
//
// Queueing preserves what the firmware meant to send. It is flushed whenever
// the host starts a new command, so a desync cannot outlive one exchange.
// 512, not 16. The queue has to hold the largest burst the firmware can emit
// while the ZX side is not executing, and that is not a 2-byte GET_RZN reply:
// GET_LNG answers with OUTDATA E=0, i.e. a FULL 256 BYTES (the file name), sent
// back-to-back because WDN gives up waiting for the host after 256 polls. With
// a 16-deep ring the host read sixteen bytes and then waited forever for the
// seventeenth, which we had already dropped — INI_E never returns and the whole
// UI is dead while the card happily keeps playing (hw 2026-08-06: fr=39, brk=0,
// flags=01, host parked at ret=8B9D). 512 leaves 2x margin over the worst case.
#define GS_G2H_SIZE 512
#define GS_G2H_MASK (GS_G2H_SIZE - 1)
static GS_OVL_BSS volatile uint8_t  s_g2h_buf[GS_G2H_SIZE];
static volatile uint32_t s_g2h_w = 0, s_g2h_r = 0;
static inline bool gs_g2h_empty() { return s_g2h_w == s_g2h_r; }

#if NGS_TRACE
// Handshake recorder. Only the SIX events that make up a command exchange are
// logged — they happen at command rate, not stream rate, so a 16-deep ring is
// free. The status polls (#BB / ZXSTAT) are deliberately excluded: they are the
// 100k/s noise this is meant to see through.
//   P host wrote #B3 (parameter)      D card read port 2 (took it)
//   C host wrote #BB (command)        K card cleared the command bit
//   W card wrote port 3 (answer)      R host read #B3 (took it)
//   N host wrote #33 (GSCTR: reset/NMI/LED) — data is the byte written
// Two more tags existed briefly while hunting a wedge and were removed once it
// was found: `X<site>` on every D7 clear and `Q<cmd>@<pc>` on every command
// pop. Both are cheap to reinstate (see git history) and both settled real
// questions — X proved the clears were legitimate, Q proved the command FIFO
// hands each command to the right waiter — so reach for them again rather
// than reasoning about those two mechanisms from the outside.
// N matters more than it looks: a protocol can be driven entirely by NMI with
// the command port barely used, and then a ring without it shows half the
// conversation and every read of it is guesswork (hw 2026-08-07, TheLink: its
// per-frame exchange is OUT (#33),#40 → card's NMI handler answers → host reads,
// and none of the NMIs were in the ring).
// Printed by the MP3 health line, so a wedge shows its own last 16 steps.
// 64 deep, and consecutive repeats of the same (tag,data) collapse into a
// count. A polling UI otherwise fills the whole window with one W/R pair and
// buries the command sequence that led there — which is the part worth seeing.
#define GS_HS_SIZE 64
#define GS_HS_MASK (GS_HS_SIZE - 1)
struct GsHsEntry { uint8_t tag, data, st, rep; };
static volatile GsHsEntry s_hs[GS_HS_SIZE];
static volatile uint32_t  s_hs_pos = 0;
// The ring does NOT freeze any more, and must not be taught to again.
//
// Freezing was there on the theory that constant polling would bury the wedge
// under idle traffic — but status polls are deliberately never recorded, so a
// wedged machine emits no events at all and the ring already retains its last
// entries indefinitely. The freeze protected nothing and destroyed evidence
// twice in one session: once tripping during the card's 1-2 s SD boot (a long
// quiet stretch by definition) so a whole capture came back as
// "NGS hs: [frozen]" with zero entries, and once landing BETWEEN the two gs_hs
// calls inside a single hostReadB3 — the ring ended `... W90 X01` with the `R`
// that belonged to it dropped, which reads as "the host never took the byte"
// and is the opposite of what happened.
static volatile uint8_t  s_hs_last_p = 0;
void gs_dbg_hs_arm(void) { }
static inline void __not_in_flash_func(gs_hs)(uint8_t tag, uint8_t data, uint8_t st) {
    uint32_t last = s_hs_pos - 1;
    if (s_hs_pos) {
        volatile GsHsEntry& e = s_hs[last & GS_HS_MASK];
        if (e.tag == tag && e.data == data && e.rep < 250) { e.rep++; return; }
    }
    uint32_t i = __atomic_fetch_add(&s_hs_pos, 1, __ATOMIC_RELAXED) & GS_HS_MASK;
    s_hs[i].tag = tag; s_hs[i].data = data; s_hs[i].st = st; s_hs[i].rep = 0;
}
void gs_dbg_handshake(char* out, int cap) {
    uint32_t end = s_hs_pos;
    int n = 0;
    out[0] = 0;
    // Print the NEWEST entries that fit, not the oldest. Filling forward and
    // stopping at `cap` drops the tail — which is the only part that matters,
    // since the last few exchanges before a wedge are what name it (hw
    // 2026-08-07: the line ended mid-token at "... C01 W80 R8", so the events
    // at the actual failure were the ones thrown away). Walk back from the end
    // budgeting worst-case width, then print forward from there.
    uint32_t oldest = (end >= GS_HS_SIZE ? end - GS_HS_SIZE : 0);
    uint32_t first = oldest;
    //
    // The budget below is the ONLY limit — the print loop must not carry a
    // second, different one. It used to stop at `n < cap - 8` while the budget
    // filled to `cap - 4`, so the last entries were selected and then silently
    // dropped again: the ring came back ending `... W90 X01` with the `R90`
    // that immediately follows it in hostReadB3 missing, which reads as "the
    // host never took the byte" — the exact opposite of what happened, and two
    // rounds of chasing a nonexistent lost flag (hw 2026-08-07).
    {
        int budget = cap - n - 4;   // ".. " marker + NUL
        uint32_t k = end;
        while (k > first) {
            const volatile GsHsEntry& e = s_hs[(k - 1) & GS_HS_MASK];
            int w = e.rep ? 9 : 4;          // "Xnn*rrr " / "Xnn "
            if (budget < w) break;
            budget -= w;
            k--;
        }
        first = k;
    }
    // Say so when the window dropped older entries, so a partial ring is never
    // mistaken for the whole conversation.
    if (first != oldest) n += snprintf(out + n, cap - n, ".. ");
    for (uint32_t k = first; k < end; k++) {
        const volatile GsHsEntry& e = s_hs[k & GS_HS_MASK];
        if (e.rep) n += snprintf(out + n, cap - n, "%c%02X*%u ", e.tag ? e.tag : '?', e.data, e.rep + 1);
        else       n += snprintf(out + n, cap - n, "%c%02X ",    e.tag ? e.tag : '?', e.data);
    }
    out[n > 0 ? n : 0] = 0;
}
#else
#define gs_hs(tag, data, st) ((void)0)
#endif

extern uint8_t* PSRAM_DATA;
extern uint32_t butter_psram_size();

// SPI PSRAM (non-butter) backend — used when butter XIP isn't available
// (e.g. MURM PCB on RP2350 has plain SPI PSRAM on GP18-21, not dedicated
// chip-select). Access is ~30× slower than XIP (~1.4 MB/s vs ~50 MB/s),
// every transaction goes through one PIO state machine shared with core0.
// Audio quality on this path is best-effort — simple AY/PT3 may work,
// MOD playback will likely glitch when core0 is busy with PSRAM.
#include "drivers/psram/psram_spi.h"
#include <stdio.h>

// Backend selection: when true, s_gs_ram_base is an offset into SPI PSRAM
// (use read*/write*psram); when false, s_gs_ram is a direct pointer
// (butter XIP @ 0x11000000).
static bool     s_gs_use_spi  = false;
static uint32_t s_gs_ram_base = 0;

// Legacy GS_DIAG / GS_DIAG_HOST removed — replaced by the gs_trace ring buffer.
#define GS_DIAG(fmt, ...) do {} while(0)
#define GS_DIAG_HOST(fmt, ...) do {} while(0)
extern int butter_pages;

#include "speccy/core/MemESP.h"
#include "speccy/devices/storage/DivMMC.h"
#include "app/Buffer.h"

// Host Z80 PC proxy. Defined in Ports.cpp where Z80_JLS/z80.h is included.
// We can't pull that header in here because Z80_redcode.h already defines
// a different `struct Z80`, so the two TUs must stay disjoint.
extern "C" uint16_t gs_host_z80_pc(void);
// Video.cpp: TS-Conf lines on core1 right now. A FLAG, not a call — the code
// behind it lives in the TS-Conf overlay and GS::pump runs on every machine.
extern "C" volatile bool g_ts_c1_live;
extern "C" uint16_t gs_host_z80_ret(void);

// =================================================================
// GS port-IO trace ring buffer (debug-only)
// =================================================================
// Compile-time gated: define GS_DEBUG_TRACE to enable the 48 KB ring +
// auto-dump triggers + work_ram dump. Off by default — these tools cost
// ~50 KB SRAM and are only useful when debugging GS protocol issues like
// the ZP4/ZPlayer4 port 0x02 latch fix. When disabled, all trace calls
// compile to no-ops and traceDump/dumpWorkRam stub out.

// Trace event kinds (used in TR_* constants below).
enum {
    TR_BBw    = 1,  TR_B3w    = 2,  TR_BBr    = 3,  TR_B3r    = 4,
    TR_IN01   = 5,  TR_IN02   = 6,  TR_OUT03  = 7,  TR_OUT05  = 8,
    TR_IN05   = 9,  TR_BOOT   = 10, TR_MAIN   = 11, TR_OUT02  = 12,
    TR_RESET  = 13,
};

#ifdef GS_DEBUG_TRACE

struct GsTraceEntry {
    uint32_t us;
    uint16_t pc_zx;
    uint16_t pc_gs;
    uint8_t  kind;
    uint8_t  data;
    uint8_t  st;
    uint8_t  pad;
};

// 1024 entries = 12 KB. 4096 (48 KB) OOM-panicked a NeoGS+MP3 build at
// VIDEO::Init (hw 2026-08-05: freeHeap was ~99 KB before video); the failure
// windows under investigation span tens of events, so a shorter ring loses
// nothing that matters.
#define GS_TRACE_SIZE 1024
#define GS_TRACE_MASK (GS_TRACE_SIZE - 1)
static GsTraceEntry s_trace[GS_TRACE_SIZE];
static volatile uint32_t s_trace_pos = 0;
static volatile bool s_trace_dump_pending = false;
static volatile bool s_trace_dumped_on_reset = false;

static const char* gs_trace_kind_name(uint8_t k) {
    switch (k) {
        case TR_BBw:   return "BBw  ";
        case TR_B3w:   return "B3w  ";
        case TR_BBr:   return "BBr  ";
        case TR_B3r:   return "B3r  ";
        case TR_IN01:  return "IN01 ";
        case TR_IN02:  return "IN02 ";
        case TR_OUT03: return "OUT03";
        case TR_OUT05: return "OUT05";
        case TR_IN05:  return "IN05 ";
        case TR_BOOT:  return "BOOT ";
        case TR_MAIN:  return "MAIN ";
        case TR_OUT02: return "OUT02";
        case TR_RESET: return "RESET";
        default:       return "?    ";
    }
}

#else  // !GS_DEBUG_TRACE — stubs

#define gs_trace_host(kind, data, st)  do { (void)(data); (void)(st); } while (0)
#define gs_trace_gs(kind, data, st)    do { (void)(data); (void)(st); } while (0)

#endif

// gs_trace_host / gs_trace_gs (debug build) are defined further down (after
// s_cpu and the host PC accessor are both in scope).

bool     GS::enabled       = false;
bool     GS::neogs         = false;
volatile bool GS::idleThrottled = false;
uint32_t GS::gs_ram_size   = 0;
volatile uint8_t  GS::reg_command   = 0;
volatile uint8_t  GS::reg_data_zx   = 0;
volatile uint8_t  GS::reg_data_gs   = 0;
volatile uint8_t  GS::reg_status    = 0;
uint8_t  GS::reg_page      = 0;
uint8_t  GS::reg_vol[8]    = {0,0,0,0,0,0,0,0};
uint8_t  GS::reg_ch[8]     = {0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80};
volatile uint32_t GS::int_count = 0;
volatile uint32_t GS::hostB3Bytes = 0, GS::hostB3WaitUs = 0;

static GS_OVL_BSS Z80 s_cpu;
static uint8_t* s_gs_ram      = nullptr;
static uint32_t s_gs_ram_mask = 0;
static uint32_t s_int_timer_ts = 0;
static bool     s_int_pending  = false;
// GS-Z80 runs from core1 (pump), while machine reset/OSD commands happen on
// core0. Guard whole-state mutations against z80_run() being in flight; otherwise
// F12 can reset s_cpu/rings/FIFOs halfway through an instruction and leave GS in
// a "sometimes clean, sometimes distorted" state.
enum : uint32_t {
    GS_RUN_IDLE      = 0,
    GS_RUN_PUMPING   = 1,
    GS_RUN_RESETTING = 2,
};
static volatile uint32_t s_run_state = GS_RUN_IDLE;
// Wall-clock anchor for pump(). 0 means "uninitialized — sample on next
// pump call"; reset() clears it so a paused/restarted GS doesn't try to
// catch up time spent paused.
static uint32_t s_pump_last_us = 0;
extern "C" { volatile uint32_t gs_pump_last_us; }   // PcProf.cpp PCPROF_GSGAP: the core1 sampler's "card starving" gate
static int32_t  s_pump_credit_t = 0;
static uint32_t s_pump_frac_t = 0;
// Idle throttle. An "unused" card is not idle on real hardware or here: fw 1.11
// runs its 37.5 kHz INT mixer plus the dispatcher poll loop at full clock, and
// emulating that costs most of core1 (~25 cycles per GS T-state) — which the
// TS-Conf line renderer on the same core then has to fight for (hw 2026-09-07:
// TS-Conf + NeoGS enabled but unused → FPS/IDL sag). When nothing can observe
// the card's pace — host silent on #B3/#BB/#33 for GS_IDLE_US AND the mixed DAC
// output flat for GS_IDLE_US (the card's only two outputs; it has no clock of
// its own) — pump() advances GS time at 1/2^GS_IDLE_SHIFT of wall clock. The
// first host access ends it on the next pump() call (microseconds), long before
// the card would have answered a command anyway. Boot is excluded (turbo-boot
// gate is g_gs_main_loop, same as here); a player polling status keeps the card
// at full speed by definition.
static constexpr uint32_t GS_IDLE_US    = 500000;   // both silences required, wall time
static constexpr unsigned GS_IDLE_SHIFT = 3;        // 1/8 wall clock while idle
// "Making sound" is a VARYING output, not a moving one. The channel latches
// hold whatever the firmware last wrote and an idle mixer dithers around that
// DC value, so a detector that stamped on any 1-LSB step never let the throttle
// hold: hw 2026-09-08 logged 898 throttle episodes in a single session — it
// re-armed roughly every 0.7 s and the GS-Z80 ran at FULL clock on core1 in
// between, beside the TS renderer. That is the "fishbone plus an unused GS
// still drops frames while fishbone alone is stable" report. Peak-to-peak per
// channel over a short window instead: DC offset and +/-1 dither never clear
// the deadband, any real tune clears it inside one window (50 ms holds a full
// cycle of even a 20 Hz tone, and ten of them fit in GS_IDLE_US).
static constexpr uint32_t GS_PP_WINDOW_US = 50000;
static constexpr uint8_t  GS_PP_DEADBAND  = 2;      // peak-to-peak > this = sound
static volatile uint32_t s_host_last_us  = 0;       // core0: last host port access
static volatile uint32_t s_out_change_us = 0;       // core0 audio IRQ: last change of the mixed output
static volatile bool     s_idle_throttled = false;  // core1: pump running at reduced rate
static volatile uint32_t s_idle_entries = 0;        // diagnostics: throttle episodes
static constexpr uint32_t GS_IDLE_BACKOFF_US = 100; // throttled: sleep between empty pump() calls
static uint32_t          s_idle_next_us = 0;        // core1: next pump() entry while throttled
static inline void gs_host_touch() { s_host_last_us = time_us_32(); }
// s_gs_booted: set on first GS OUT(03) (end of RAM test).
// g_gs_main_loop: set on second GS OUT(03) (end of C000 init — command
// dispatch table ready). Also set if GS polls port 4 from main loop PCs.
// hostWriteBB spinwaits on g_gs_main_loop before asserting D0.
static volatile bool s_gs_booted    = false;
volatile bool g_gs_main_loop = false;   // GS.h: the TS frame loop reads it (NeoGS boot slicing)

#ifdef GS_DEBUG_TRACE
// Dedup: status-poll reads (BBr) repeat tens of thousands of times in tight
// loops while ZP4 waits for D0/D7 transitions — useless noise that blows out
// the ring. Same kind + same PC = same call site, dedup ignoring data/st
// changes. We require the slot to currently hold an entry of this kind (no
// slot reuse) to avoid hijacking unrelated entries.
//
// The ring is single-producer-per-core but two cores write — that's fine for
// dedup correctness, since each kind is touched mostly from one side
// (BBr/B3r/BBw/B3w from host=core0; IN01/IN02/OUT03/OUT05/IN05/OUT02 from
// gs=core1). Cross-side races just result in occasional missed dedup.
static volatile uint32_t s_trace_last_idx[16];

static inline bool __not_in_flash_func(gs_trace_dedup)(uint8_t kind, uint16_t pc_zx, uint16_t pc_gs) {
    if (kind >= 16) return false;
    uint32_t idx = s_trace_last_idx[kind];
    GsTraceEntry& e = s_trace[idx & GS_TRACE_MASK];
    if (e.kind == kind && e.pc_zx == pc_zx && e.pc_gs == pc_gs) {
        if (e.pad < 255) e.pad++;
        return true;
    }
    return false;
}

static inline void __not_in_flash_func(gs_trace_host)(uint8_t kind, uint8_t data, uint8_t st) {
    uint16_t pc = gs_host_z80_pc();
    if (gs_trace_dedup(kind, pc, 0)) return;
    uint32_t pos = __atomic_fetch_add(&s_trace_pos, 1, __ATOMIC_RELAXED);
    GsTraceEntry& e = s_trace[pos & GS_TRACE_MASK];
    e.us = time_us_32(); e.pc_zx = pc; e.pc_gs = 0;
    e.kind = kind; e.data = data; e.st = st; e.pad = 0;
    if (kind < 16) s_trace_last_idx[kind] = pos;
}
static inline void __not_in_flash_func(gs_trace_gs)(uint8_t kind, uint8_t data, uint8_t st) {
    uint16_t pc = Z80_PC(s_cpu);
    if (gs_trace_dedup(kind, 0, pc)) return;
    uint32_t pos = __atomic_fetch_add(&s_trace_pos, 1, __ATOMIC_RELAXED);
    GsTraceEntry& e = s_trace[pos & GS_TRACE_MASK];
    e.us = time_us_32(); e.pc_zx = 0; e.pc_gs = pc;
    e.kind = kind; e.data = data; e.st = st; e.pad = 0;
    if (kind < 16) s_trace_last_idx[kind] = pos;
}
#endif  // GS_DEBUG_TRACE

// Perf counters are compile-gated: volatile increments in the core1 hot
// path (pump/gs_pc_read/host IO) survive optimization even when the
// once-per-second log below is disabled, so keep them out of release
// builds entirely. Enable with -DGS_PERF_TRACE=ON in CMake.
#if GS_PERF_TRACE
#define GS_PERF(stmt) stmt
#else
#define GS_PERF(stmt) ((void)0)
#endif

#if GS_PERF_TRACE
// Cache stats: hit/miss counts per second to gauge how often gs_pc_read
// has to fetch a fresh 64-byte line from PSRAM (vs hitting in SRAM cache).
// High miss count during slow seconds = GS-Z80 thrashing PSRAM and
// fighting core0 for the bus.
static volatile uint32_t s_perf_pc_hit  = 0;
static volatile uint32_t s_perf_pc_miss = 0;

// Performance counters polled once per second by pollPerf() from core0.
// Collected on core1 in pump()/step()/gs_cb_in to give a snapshot of how
// busy GS-Z80 is and where its time goes; cross-correlated with core0's
// per-frame IDL minimum to spot stalls.
static volatile uint32_t s_perf_pump_calls = 0;     // total pump() entries
static volatile uint32_t s_perf_idle_calls = 0;     // pump() entries taken at the idle rate
static volatile uint32_t s_perf_pump_skip  = 0;     // pump() returned early (ring full)
static volatile uint32_t s_perf_dt_max     = 0;     // longest gap between pump() calls (µs)
static volatile uint32_t s_perf_dt_clamps  = 0;     // gaps > 1 ms (GS time silently dropped)
static volatile int32_t  s_perf_credit_max = 0;     // deepest T-state backlog seen
static volatile uint32_t s_perf_tstates    = 0;     // GS-Z80 T-states executed
static volatile uint32_t s_perf_p04_total  = 0;     // total IN port 04 reads
static volatile uint32_t s_perf_p04_spin   = 0;     // IN port 04 reads where PC == prev PC (spinwait)
static volatile uint16_t s_perf_p04_pc     = 0;     // last PC of port-04 read (for spinwait detection)

// Audio-path counters. The MHz/credit figures above describe the PRODUCER
// (GS-Z80 on core1); these describe what actually reaches the DAC, which is
// where "GS is too slow" becomes audible. One ring entry is produced per GS
// INT tick (nominal GS_INT_HZ = 37500/s) and consumed by getLiveLR from the
// core0 audio IRQ at 31250/s with 6:5 fractional decimation, so a healthy
// second reads int≈37500 with und/part/full all zero.
static volatile uint32_t s_perf_ints       = 0;     // INT ticks = ring samples produced
static volatile uint32_t s_perf_ring_full  = 0;     // pump() refused to produce: ring >=7/8
static volatile uint32_t s_perf_ring_und   = 0;     // getLiveLR: ring empty, last sample held
static volatile uint32_t s_perf_ring_part  = 0;     // getLiveLR: fewer entries than 1.2 needed
static volatile uint32_t s_perf_ring_min   = 0xFFFFFFFFu;  // consumer-side depth watermarks
static volatile uint32_t s_perf_ring_max   = 0;
static volatile uint32_t s_perf_clip       = 0;     // gs_to_u8 clamped at 0 or 255

// Core0-side counters updated from ESPectrum.cpp main frame loop. extern
// so the cross-module reference stays simple.
volatile int32_t  gs_perf_idle_min        = 0x7FFFFFFF;
volatile uint32_t gs_perf_idle_neg_frames = 0;
volatile uint32_t gs_perf_frames          = 0;
// Core0-side host IO counters
static volatile uint32_t s_perf_h_b3w   = 0;
static volatile uint32_t s_perf_h_b3r   = 0;
static volatile uint32_t s_perf_h_bbw   = 0;
static volatile uint32_t s_perf_h_bbr   = 0;
static volatile uint32_t s_perf_h_spin_us = 0;     // total spinwait µs/sec in hostWriteB3
#endif  // GS_PERF_TRACE

// Core1 liveness for the "GS-Z80 stopped ticking for 99 s while the host polled
// #BB" investigation: a frozen `pe` with rs=1 is the signature of the step()
// spin-with-the-lock-held bug class, so keep these — but only in builds that
// can show them. They are reported by the NGS_TRACE line and nowhere else, and
// they are two VOLATILE read-modify-writes on the single hottest path in the
// emulator: pump() runs up to 1.1M times a second (hw 2026-08-06), so leaving
// them always-on spent a measurable slice of core1 on counters no release build
// ever reads. GS_PERF(...) is not the right gate — the whole point is that they
// survive when the perf counters are off.
#if NGS_TRACE
#define GS_DBG_PUMP(stmt) stmt
volatile uint32_t gs_dbg_pump_entries = 0;
volatile uint32_t gs_dbg_pump_exits   = 0;
#else
#define GS_DBG_PUMP(stmt) ((void)0)
#endif

static inline bool __not_in_flash_func(gs_try_begin_pump)() {
    uint32_t expected = GS_RUN_IDLE;
    return __atomic_compare_exchange_n(&s_run_state, &expected, GS_RUN_PUMPING,
                                       false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static inline void __not_in_flash_func(gs_end_pump)() {
    __atomic_store_n(&s_run_state, GS_RUN_IDLE, __ATOMIC_RELEASE);
}

// Begin-reset timeout diagnostic: core1's run state is stuck (pump never
// returned to IDLE) — snapshot where the GS-Z80 was. Racy reads, log-only.
static void gs_begin_reset_stuck_dump() {
    Debug::log("GS: begin_reset stuck 500ms (state=%u) — forcing. GS-Z80 PC=%04X SP=%04X",
               (unsigned)s_run_state,
               (unsigned)Z80_PC(s_cpu), (unsigned)Z80_SP(s_cpu));
}

static inline void __not_in_flash_func(gs_begin_reset)() {
    uint32_t t0 = time_us_32();
    for (;;) {
        uint32_t expected = GS_RUN_IDLE;
        if (__atomic_compare_exchange_n(&s_run_state, &expected, GS_RUN_RESETTING,
                                        false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            return;
        }
        // Never spin forever: if core1 died or wedged inside pump() (run
        // state stuck at PUMPING), an unbounded wait turns every machine
        // reset (F11) into a hard freeze of the whole firmware. Take the
        // reset by force after 500 ms and log what core1 was doing — the
        // GS-Z80 restarts from clean state right after, which is exactly
        // what the reset wanted anyway.
        if (time_us_32() - t0 > 500000u) {
            gs_begin_reset_stuck_dump();
            __atomic_store_n(&s_run_state, GS_RUN_RESETTING, __ATOMIC_SEQ_CST);
            return;
        }
        tight_loop_contents();
    }
}

static inline void __not_in_flash_func(gs_end_reset)() {
    __atomic_store_n(&s_run_state, GS_RUN_IDLE, __ATOMIC_RELEASE);
}




// 16 KB work-RAM (CPU 0x4000-0x7FFF: stack, variables, DAC mirrors) kept in
// SRAM to avoid PSRAM latency on every stack push/pop and tight-loop variable
// access.  Banked sample pages (CPU 0x8000-0xFFFF, page>0) stay in PSRAM.
// Heap-allocated in GS::init() only when PSRAM is actually present at runtime.
// Boards with BUTTER_PSRAM support but no PSRAM populated (e.g. ZERO2
// without the optional PCM5122/PSRAM module) skip the allocation — saving
// ~24 KB SRAM on configurations where GS cannot run anyway.
#define GS_WORK_RAM_SIZE 0x4000
// Classic GS: the fixed 0x4000-0x7FFF window IS the upper half of RAM page 1 —
// hardware RAM 0xC000-0xFFFF, and MPAG=1 shows that same 16 KB at 0xC000-0xFFFF
// (Unreal gsz80 UpdateMemMapping: gsbankr[1] = GSRAM_M + 3*PAGE and, at page 1,
// gsbankr[3] = the same page 3; the NeoGS model here has always done it via
// s_ngs_low_ram + 0xC000). In s_gs_ram's numbering (gs_map_addr + 0x4000, i.e.
// hardware RAM address - 0x4000) page 1 bank 3 lands at GS_WORK_RAM_OFF and NOTHING
// else maps there (page 2 bank 2 starts at 0xC000), so on butter the work RAM is
// simply that slice of s_gs_ram and both windows are the same bytes. On SPI PSRAM
// the work RAM stays a dedicated SRAM buffer and page-1 bank-3 accesses are
// redirected to it (gs_p1b3). Either way a page-1 bank-3 READ bypasses the private
// prefetch cache, so a write through 0x4000-0x7FFF — the firmware's stack and mixer
// variables, the hottest write path on core1 — needs no cache invalidate and stays
// exactly as it was.
#define GS_WORK_RAM_OFF  0x8000
static uint8_t* s_gs_work_ram = nullptr;
// Backing store for the work RAM + DAC rings: butter PSRAM preferred (frees ~32 KB
// SRAM on PSRAM boards), heap fallback. NEED_POINTER keeps them addressable for the
// core1 Z80 hot path (SPI PSRAM / SD-swap are never picked → SPI-only boards keep
// them in SRAM, same as before). The PC prefetch cache stays in SRAM (new[]) — it
// exists to HIDE sample-RAM latency, so moving it into PSRAM would defeat it.
static Buffer s_workRamBuf, s_ringLBuf, s_ringRBuf;

// Host→GS FIFO. Some loaders (e.g. FH1_GS_TZ.scl) stream samples into port
// 0xB3 in a tight LD A,(HL) / OUT (B3),A loop with no IN (BB) handshake,
// running ~50000 bytes/sec — faster than the GS firmware's IN A,(2) per-INT
// drain rate (~37500/sec). Without buffering, every host OUT would race
// reg_data_zx and either stall core0 in hostWriteB3's 1 ms spinwait
// (FPS→1) or silently drop a byte (sample bank shifts → no audio after
// load). The FIFO absorbs the burst at host speed and GS-Z80 drains at its
// own pace.
//
// Single-producer (core0 host) / single-consumer (core1 GS-Z80). Power-of-2
// size with mask wrapping; volatile uint32_t pos atomic on ARM.
#define GS_HOST_FIFO_SIZE 512
#define GS_HOST_FIFO_MASK (GS_HOST_FIFO_SIZE - 1)
static GS_OVL_BSS uint8_t s_host_fifo[GS_HOST_FIFO_SIZE];
static volatile uint32_t s_host_fifo_w = 0;
static volatile uint32_t s_host_fifo_r = 0;
// REAL consumption counter (core1 pops only). The pacing/rot logic below must
// gauge consumer liveness by this, NOT by s_host_fifo_r: hostWriteB3's
// overflow drop-oldest also advances r from core0, and during a dead blast
// (ZP4 streaming into a card that is not receiving) those drops faked a live
// consumer — every blast byte then paid the full 15 ms pacing timeout and the
// rot-flush timer never expired (hw 2026-08-10, "ZP4 все еще тормозит").
static volatile uint32_t s_h2c_pops = 0;

// Same FIFO for command port BB. FH1_GS_TZ.scl streams interleaved
// CMD/DATA pairs (OUT BB,A; OUT B3,A; ...) at thousands per second; the
// scalar reg_command was getting overwritten before firmware could read
// it via IN A,(1), so only the LAST of each burst survived. With a FIFO
// the firmware sees every command in order.
#define GS_CMD_FIFO_SIZE 256
#define GS_CMD_FIFO_MASK (GS_CMD_FIFO_SIZE - 1)
static GS_OVL_BSS uint8_t s_cmd_fifo[GS_CMD_FIFO_SIZE];
static volatile uint32_t s_cmd_fifo_w = 0;
static volatile uint32_t s_cmd_fifo_r = 0;
// Card-side activity counters for the stale-command flush in hostReadBB: reads
// of the command port (IN 01) and acknowledges (port 05, read or write).
static volatile uint32_t s_cmd_reads = 0;
static volatile uint32_t s_cmd_acks  = 0;

// DAC snapshot ring buffer. Producer: step() pushes at each INT (37500 Hz
// avg, jittery during core1 stalls). Consumer: pcm_call_inner timer IRQ at
// steady 31250 Hz with 6:5 fractional decimation. 1024 entries ≈ 27 ms of
// GS-time — absorbs typical 10-25 ms core1 slowdowns (heavy core0 PSRAM use,
// sustained OSD activity) without draining. Single-writer (core1 main) /
// single-reader (core1 IRQ preempts main) — volatile wpos/rpos atomic on ARM.
// Depth is per-board and therefore RUNTIME (power of two either way, so the mask
// stays a mask). Butter-PSRAM boards keep 4096 entries ≈ 109 ms — they cost no SRAM
// there, the rings live in XIP. A butter-less board pays both rings out of the heap
// (NEED_POINTER cannot be served from SPI PSRAM), and 2×8 KB is the difference
// between General Sound fitting beside Gigascreen and not: 38.9 KB wanted against
// 42.5 KB free left a 6.6 KB deficit under the 10 KB safety margin (m1p2, hw
// 2026-08-13). 2048 entries ≈ 55 ms is still 2.7 frames of slack against the
// 10-25 ms core1 stalls this ring exists to absorb.
#define GS_RING_SIZE_MAX 4096
static uint32_t s_ring_size = GS_RING_SIZE_MAX;
static uint32_t s_ring_mask = GS_RING_SIZE_MAX - 1;
#define GS_RING_SIZE (s_ring_size)
#define GS_RING_MASK (s_ring_mask)
static int16_t* s_ring_L = nullptr;
static int16_t* s_ring_R = nullptr;
static volatile uint32_t s_ring_wpos = 0;
static volatile uint32_t s_ring_rpos = 0;
static uint32_t s_drain_frac = 0;

// Real GS hardware is 12 MHz, INT every 320 T = 37500 Hz. Unreal runs at
// 24/640 for extra compute headroom, but our redcode emulator on PSRAM-backed
// RAM caps at ~18 T/µs effective, so 24 MHz target under-delivers (measured
// ~77% → 29 kHz IRQ, pitch shifted ~25% low). 12 MHz + 320 T is well within
// capacity and matches native GS firmware timing exactly.
static constexpr uint32_t GS_CLOCK_TABLE[5] = {12000000, 13125000, 14000000, 20000000, 24000000};
static constexpr uint32_t GS_INT_HZ         = 37500;
static uint32_t           GS_CLOCK_HZ       = 13125000;  // set in init() from Config::gs_clock
static uint32_t           GS_INT_PERIOD     = 350;        // set in init()
// Derived from GS_CLOCK_HZ, recomputed only when the clock changes. Both exist
// to keep divisions out of pump(), which runs up to 1.1M times a second:
//   s_t_per_us_q16 — T-states per microsecond, Q16
//   s_credit_cap   — backlog ceiling, GS_CLOCK_HZ/500 ≈ 2 ms of GS time
static uint32_t           s_t_per_us_q16    = (13125000ull << 16) / 1000000u;
static int32_t            s_credit_cap      = 13125000 / 500;
// GS::setAhead: the card may run this far AHEAD of the wall clock (ms), 0 = the default
// 2 ms cushion. A renderer sharing core1 (the eLeMeNt's HGFX pair draw, 14-20 ms a
// frame) leaves the card a third of its rate for that long; with a 2 ms backlog cap and
// a 3.4 ms ring the deficit is a sample hold every few ms (hw 2026-11-16, LIMSHOWM:
// `ring=1..129 und=500-3500/s rate=36375`, the drain already at -3 %). Ahead, the card
// banks up to s_ahead_ms of credit through the draw (s_dt_cap_us lets the gaps count),
// drains it at emulation speed on the free stretches, and the ring parks s_ring_target
// deep (set below GS_RING_TARGET) so the output never runs dry meanwhile.
static uint32_t           s_ahead_ms        = 0;
static uint32_t           s_dt_cap_us       = 1000;
static volatile uint32_t  s_ahead_inject_t  = 0;   // core1 adds it to the credit once: the ring fills at once, not at -3 %
static inline void gs_derive_clock_consts() {
    s_t_per_us_q16 = (uint32_t)(((uint64_t)GS_CLOCK_HZ << 16) / 1000000u);
    s_credit_cap   = (int32_t)(GS_CLOCK_HZ / 1000u * (s_ahead_ms ? s_ahead_ms : 2u));
}

// Adaptive-drain state (consumer side, see getLiveLR). Target depth is the
// cushion the controller aims to keep: 128 entries ≈ 3.4 ms of GS time, which
// covers the observed pump jitter (dtmax ~0.5 ms) with margin while adding
// only that much latency. Correction is bounded to ±3% of the nominal rate —
// a tempo offset that small is inaudible, and anything needing more is a
// genuine capacity problem to solve by lowering the emulated GS clock.
//
// These exact constants are a LISTENING result, not a tuning target — hw
// 2026-08-06, NeoGS @24 MHz on 504 MHz (core1 sustains ~23.7 MHz = a steady
// ~0.8% sample deficit). This shape scored best by ear (ring 11..144, und=0)
// even though its `rate` visibly wanders ±1.6%; two attempts to calm that
// number were BOTH judged worse on hw despite equal-or-better counters, so do
// not "fix" the wander on the strength of the log alone:
//   · 16-window IIR on the measurement, gain unchanged — underruns came back
//     and the ripple grew (ring 1..174). Per-window gain 0.26 against a
//     16-window lag is well past where the loop stays damped.
//   · Feed-forward from the produced-sample count (65 ms window) + weak trim,
//     target raised to 320. Counters were the cleanest of all four variants
//     (und=0, ring 101..443, rate ±170) and it still sounded worse — the
//     suspects are the 8.5 ms of added latency and the slower recentring.
// What the servo demonstrably does is CENTRE the buffer, not suppress ripple:
// without it the ring sat at 1..78 with its trough on the floor, with it at
// 11..144 — same ripple, lifted clear.
static constexpr uint32_t GS_RING_TARGET  = 128;
static uint32_t           s_ring_target   = GS_RING_TARGET;   // GS::setAhead raises it
static constexpr uint32_t GS_DEPTH_WINDOW = 256;      // calls per update (~8 ms)
static constexpr int32_t  GS_DRAIN_GAIN   = 16;       // rate units per entry of error
static constexpr uint32_t GS_DRAIN_MIN    = GS_INT_HZ - GS_INT_HZ * 3 / 100;
static constexpr uint32_t GS_DRAIN_MAX    = GS_INT_HZ + GS_INT_HZ * 3 / 100;
static uint32_t s_drain_rate = GS_INT_HZ;
static uint32_t s_depth_acc  = 0;
static uint32_t s_depth_cnt  = 0;

static inline uint32_t __not_in_flash_func(gs_map_addr)(uint16_t address) {
    return (uint32_t)(GS::reg_page - 1) * 0x8000u + (address - 0x8000u);
}

// Classic GS: is this banked access the page-1 bank-3 alias of the fixed
// 0x4000-0x7FFF work RAM? (See GS_WORK_RAM_OFF.) Served straight from
// s_gs_work_ram, never through the prefetch cache.
static inline bool __not_in_flash_func(gs_p1b3)(uint16_t address) {
    return GS::reg_page == 1 && address >= 0xC000;
}

// =================================================================
// NeoGS state
// =================================================================
// GSCFG0 bits (ports.inc): b0 NOROM, b1 RAMRO, b2 8CHANS, b3 EXPAG,
// b4-5 CKSEL, b6 PAN4CH, b7 INV7B. Reset value 0x30 = CKSEL {1,1} = 10 MHz,
// ROM mapped, 4 channels.
#define NGS_CFG0_RESET   0x30
#define NGS_LOW_RAM_SIZE 0x10000   // physical RAM pages 0+1, pointer-backed
// C linkage: the redcode core reads it in its inlined write path (Z80_compat.h, GS_Z80_INLINE_MEM).
extern "C" { bool s_ngs = false; }      // mirror of GS::neogs for hot paths
static uint8_t  s_ngs_cfg0   = NGS_CFG0_RESET;
static uint8_t  s_ngs_mpag   = 0;     // MPAG   #00
static uint8_t  s_ngs_pg2_b0 = 0;     // RTL mode_pg2[0] latch — only #0A reads it (ngs_damnport1)
static uint8_t  s_ngs_mpagex = 0;     // MPAGEX #10
static uint8_t  s_ngs_intena = 0x01;  // INTENA #0C (b0 timer, b1 SD-DMA, b2 MP3-DMA)
static uint8_t  s_ngs_intreq = 0;     // INTREQ #0D
static uint8_t  s_ngs_tim_frq = 0;    // TIM_FRQ #0E
static uint8_t  s_ngs_sctrl  = 0x03;  // SCTRL #11 (SDNCS=1, MCNCS=1 — both inactive)
static uint8_t  s_ngs_led    = 0;     // LEDCTR #01 (b0: 0 = LED on)
static uint8_t  s_ngs_win[4] = {0,0,0,0};  // WIN0-3 #20-#23 — latched, not implemented
static uint8_t  s_ngs_dma_mod = 0;    // DMA_MOD #1B (0 = none, 1 = ZX, 2 = SD, 3 = MP3)
static uint8_t  s_ngs_dma_cst = 0;    // DMA_CST #1F (b7 = run)
// ZX-DMA (module 1) state. dma_addr is a 22-bit LINEAR card-RAM address
// (dma_zx.v: HAD = a[21:16], MAD = a[15:8], LAD = a[7:0]) that post-increments
// on every host access through the window. s_ngs_dma_pre is the FPGA's read
// pipeline latch, which is why the first byte the host reads is garbage and the
// byte at the programmed address only arrives on the SECOND read
// (docs/dma_zx_doc.txt: "первый прочитанный байт - неверен").
static volatile uint32_t s_ngs_dma_pos = 0;
static volatile uint8_t  s_ngs_dma_pre = 0xFF;
// Byte counters — the whole point of the window is bulk transfer, so "did the
// host actually stream anything, and where did the address end up" is the first
// question a DMA-related hang raises. Always counted (two increments on a path
// the guest already pays a memory access for), reported under NGS_TRACE.
static volatile uint32_t s_ngs_dma_rd = 0, s_ngs_dma_wr = 0;
// Timer INT divider: TIM_FRQ selects 37500 Hz / {1,2,4,8,16,64,256,1024}.
// The DAC keeps sampling at 37500 Hz regardless — only the CPU INT divides.
static uint32_t s_ngs_int_div = 1;
static uint32_t s_ngs_int_cnt = 0;
// DAC latch channel mask for reads from 0x6000-0x7FFF: 3 (4ch/pan) or 7 (8ch).
// GS mode always 3.
static uint8_t  s_dac_mask = 3;
// Host GSCTR (#33) requests, consumed by the GS-Z80 loop on core1 — never
// mutate s_cpu from core0 while z80_run may be in flight.
static volatile bool s_ngs_nmi_pending  = false;
// Status polls issued from the fw's OWN dispatcher idle loop (PC 0x0270/0x0281
// after the IN). The idle throttle keys on this: a card executing UPLOADED code
// (TheLink's effect routines at 0x59xx, an NPL/ZP4 player) never reaches those
// PCs, however quiet its ports and its DAC are — see pump(). core1 only.
static volatile uint32_t s_fw_idle_polls   = 0;
static volatile bool s_ngs_grst_pending = false;
static volatile bool s_grst_by_guest    = false;   // the pending/running reboot was the GUEST's OUT (#33),#80
static void ngs_fw_ready();             // below hostWriteB3: the dispatcher is up after a reboot
static uint32_t s_forget_at_us = 0;   // launchStop: when to drop the old activity (0 = none)
// Cold-boot hold (see GS::pump): GS-Z80 stays parked until ESPectrum::loop
// starts pumping the SD mailbox. Set in init() for NeoGS, cleared once by
// ngsBootRelease() from core0.
static volatile bool s_ngs_boot_hold = false;
// Physical RAM pages 0+1 (64 KB, incl. the fixed 0x4000-0x7FFF work region =
// page 1 second half) — pointer-backed like GS work RAM, because firmware
// executes from page 0 when NOROM is set. Allocated as part of s_workRamBuf;
// the trailing 8 KB is the shared blank page (0xFF) that serves unpopulated
// ROM chunks.
static uint8_t*       s_ngs_low_ram = nullptr;
static const uint8_t* s_ngs_blank   = nullptr;
static uint32_t       s_ngs_ram_total = 0;   // full RAM incl. the 64 KB low part
// Per-8KB-slot banked-window offsets into the PSRAM reservation (physical
// address − 0x10000), valid only where s_fetch_page[slot] == nullptr.
// s_bank_woff mirrors it for the write path; NGS_BANK_NONE = not writable.
#define NGS_BANK_NONE 0xFFFFFFFFu
static GS_OVL_BSS uint32_t s_bank_off[8];
static uint32_t s_bank_woff[8] = {NGS_BANK_NONE, NGS_BANK_NONE, NGS_BANK_NONE, NGS_BANK_NONE,
                                  NGS_BANK_NONE, NGS_BANK_NONE, NGS_BANK_NONE, NGS_BANK_NONE};
extern "C" { GS_OVL_BSS uint8_t* s_write_page[8]; }   // C linkage: Z80_compat.h's inlined write

// Private SRAM cache for PSRAM (banked sample pages). XIP cache on RP2350 is
// shared between cores — core0 video rendering evicts lines we need. A small
// private cache in SRAM is immune to that contention.
//
// 4-way set-associative, FIFO replacement: 16 sets × 4 ways × 64 bytes = 4 KB.
// 4-way associativity is critical for 4-channel playback: all 4 channels tend
// to read at the same relative offset within their respective 32 KB pages, so
// they all map to the same direct-mapped set and thrash each other. With 4 ways,
// all 4 channels' active lines coexist without eviction.
#define GS_PC_LINE_SZ    64
#define GS_PC_LINE_BITS  6                         // log2(64)
#define GS_PC_LINE_MASK  (GS_PC_LINE_SZ - 1)
#define GS_PC_SETS       16
#define GS_PC_WAYS       4
#define GS_PC_SETS_MASK  (GS_PC_SETS - 1)
static uint8_t  (*s_pc_data)[GS_PC_WAYS][GS_PC_LINE_SZ] = nullptr;  // 4 KB
static uint32_t (*s_pc_tag)[GS_PC_WAYS] = nullptr;   // ~0u = invalid
static uint8_t  *s_pc_next = nullptr;                 // FIFO victim pointer (size GS_PC_SETS)

// Last-hit memo: when the firmware streams a sample, 64 consecutive byte
// reads land on the same cache line. A one-entry memo skips the 4-way
// associative scan on the dominant case. Set by every line that gets
// touched (hit or fill), invalidated when its line is evicted.
static uint32_t       s_pc_last_line = ~0u;
static const uint8_t* s_pc_last_buf  = nullptr;

static inline void __not_in_flash_func(gs_pc_invalidate_line)(uint32_t psram_off) {
    if (!s_pc_tag) return;   // no cache (NeoGS on butter PSRAM — see GS::init)
    uint32_t line = psram_off >> GS_PC_LINE_BITS;
    uint32_t set  = line & GS_PC_SETS_MASK;
    for (int w = 0; w < GS_PC_WAYS; w++) {
        if (s_pc_tag[set][w] == line) { s_pc_tag[set][w] = ~0u; break; }
    }
    if (s_pc_last_line == line) { s_pc_last_line = ~0u; s_pc_last_buf = nullptr; }
}

static inline zuint8 __not_in_flash_func(gs_pc_read)(uint32_t psram_off) {
    // Unreachable for NeoGS on butter (every s_fetch_page slot is a pointer
    // there, so the callers never fall through to here) — but a missed path
    // must read memory, not a null table. Butter is memory-mapped: read it.
    if (__builtin_expect(!s_pc_data, 0)) return s_gs_ram[psram_off];
    uint32_t line = psram_off >> GS_PC_LINE_BITS;
    uint32_t col  = psram_off & GS_PC_LINE_MASK;
    if (line == s_pc_last_line) { GS_PERF(s_perf_pc_hit++); return s_pc_last_buf[col]; }
    uint32_t set  = line & GS_PC_SETS_MASK;
    for (int w = 0; w < GS_PC_WAYS; w++) {
        if (s_pc_tag[set][w] == line) {
            s_pc_last_line = line;
            s_pc_last_buf  = s_pc_data[set][w];
            GS_PERF(s_perf_pc_hit++);
            return s_pc_data[set][w][col];
        }
    }
    // Miss — FIFO eviction, bulk-copy 64 bytes from PSRAM (XIP burst friendly).
    GS_PERF(s_perf_pc_miss++);
    uint8_t v = s_pc_next[set];
    s_pc_next[set] = (v + 1) & (GS_PC_WAYS - 1);
    if (s_gs_use_spi) {
        // SPI PSRAM burst reads rarely glitch under cross-core bus contention
        // (~1e-3 per fill: byte 4, LSB — the RX DMA loses arbitration and the
        // PIO autopush stalls mid-bit; see gs_spi_tcem_read_glitch memory).
        // The GS firmware boot test verifies all 2 MB through this path and
        // silently drops every page with one wrong byte (53-57 of 63 found
        // even after the psram_spi cross-core races were fixed), and MOD
        // streaming (ZPlayer) reads sample data through it while the host
        // uploads. Read until two consecutive reads agree (~7 µs extra per
        // cache miss, hit rate >98%).
        uint32_t addr = s_gs_ram_base + (line << GS_PC_LINE_BITS);
        readpsram(s_pc_data[set][v], addr, GS_PC_LINE_SZ);
        for (int attempt = 0; attempt < 4; attempt++) {
            uint8_t chk[GS_PC_LINE_SZ];
            readpsram(chk, addr, GS_PC_LINE_SZ);
            if (memcmp(chk, s_pc_data[set][v], GS_PC_LINE_SZ) == 0) break;
            memcpy(s_pc_data[set][v], chk, GS_PC_LINE_SZ);
        }
    } else {
        memcpy(s_pc_data[set][v], &s_gs_ram[line << GS_PC_LINE_BITS], GS_PC_LINE_SZ);
    }
    s_pc_tag[set][v] = line;
    s_pc_last_line = line;
    s_pc_last_buf  = s_pc_data[set][v];
    return s_pc_data[set][v][col];
}

// Page table for fast fetch/read of pointer-backed address space. GS mode
// populates slots 0-3 only (0x0000-0x7FFF: ROM + work RAM) and resolves the
// banked window with reg_page; NeoGS populates all 8 slots from
// NOROM/MPAG/MPAGEX/EXPAG (ngs_rebuild_map), leaving nullptr only where a
// window maps PSRAM-resident RAM (physical pages >= 2) — those reads go
// through s_bank_off + the SRAM prefetch cache.
extern "C" { GS_OVL_BSS const uint8_t* s_fetch_page[8]; }   // C linkage: Z80_compat.h's inlined fetch / read

static inline zuint8 __not_in_flash_func(gs_mem_raw_read)(zuint16 address) {
    const uint8_t* base = s_fetch_page[address >> 13];
    if (base) return base[address & 0x1FFF];
    if (s_ngs) return gs_pc_read(s_bank_off[address >> 13] + (address & 0x1FFF));
    if (GS::reg_page == 0) return ROM_GS_M[address - 0x8000];
    if (gs_p1b3(address)) return s_gs_work_ram[address - 0xC000];  // alias of 0x4000-0x7FFF
    // Banked sample pages — use private SRAM cache to survive core0 XIP thrash.
    uint32_t off = (gs_map_addr(address) + 0x4000) & s_gs_ram_mask;
    return gs_pc_read(off);
}

// Hot data-read path. Layout of the GS-Z80 address space for reads:
//   0x0000-0x3FFF: ROM (one of two firmware images)
//   0x4000-0x5FFF: work_ram low half — vars/stack
//   0x6000-0x7FFF: work_ram high half AND DAC latch sink (writes into
//                  reg_ch[(addr>>8)&3] on every read here, by which the
//                  firmware streams samples to the DAC).
//   0x8000-0xFFFF: banked PSRAM page (sample data) — goes through cache
//
// Use the same fetch_page table for non-banked reads (single load, no
// branches). For 0x6000-0x7FFF the cheap DAC update is folded into the
// fast path. Banked region falls through to gs_pc_read.
#if HOST_BUILD
// Host-only card memory profile (PICOSPECCY_GSMEM=1): GS-Z80 reads / writes /
// opcode fetches per 4 KB of PHYSICAL card memory, plus a 256 B PC histogram,
// dumped every ~16M opcode fetches. Finds the card's working set for an effect.
static int      s_mp_on = -1;
static uint32_t s_mp_cnt[3][1025];          // [r,w,f][4 KB block of 4 MB; 1024 = ROM/other]
static uint32_t s_mp_pc[256];
static uint32_t s_mp_fetches = 0;
static uint32_t s_mp_op[4][256];            // opcode mix per prefix plane (gs_mp_dump)
static uint8_t  s_mp_plane = 0;
static void gs_mp_dump() {
    static const char* kn[3] = { "rd", "wr", "op" };
    for (int k = 0; k < 3; k++) {
        uint64_t tot = 0; for (int i = 0; i < 1025; i++) tot += s_mp_cnt[k][i];
        char line[512]; int n = snprintf(line, sizeof line, "[GSMEM] %s total=%llu:", kn[k], (unsigned long long)tot);
        for (int t = 0; t < 12 && tot; t++) {
            int best = -1; for (int i = 0; i < 1025; i++) if (s_mp_cnt[k][i] && (best < 0 || s_mp_cnt[k][i] > s_mp_cnt[k][best])) best = i;
            if (best < 0) break;
            n += snprintf(line + n, sizeof line - n, " %s%05X:%u%%", best == 1024 ? "ROM" : "", best == 1024 ? 0 : best << 12,
                          (unsigned)(s_mp_cnt[k][best] * 100ull / tot));
            s_mp_cnt[k][best] = 0;
        }
        Debug::log("%s", line);
        memset(s_mp_cnt[k], 0, sizeof s_mp_cnt[k]);
    }
    char line[512]; int n = snprintf(line, sizeof line, "[GSMEM] pc:");
    for (int t = 0; t < 12; t++) {
        int best = 0; for (int i = 1; i < 256; i++) if (s_mp_pc[i] > s_mp_pc[best]) best = i;
        if (!s_mp_pc[best]) break;
        n += snprintf(line + n, sizeof line - n, " %04X:%u%%", best << 8, (unsigned)(s_mp_pc[best] * 100ull / s_mp_fetches));
        s_mp_pc[best] = 0;
    }
    Debug::log("%s", line);
    memset(s_mp_pc, 0, sizeof s_mp_pc);
    // [GSOPS]: the opcode mix (M1 fetches) - what z80_run's switch specialises
    // (tools/gen_gs_switch.py). Plane 0 = unprefixed, 1 = after CB, 2 = ED, 3 = DD/FD.
    static const char* pn[4] = { "", "CB", "ED", "XY" };
    for (int pl = 0; pl < 4; pl++) {
        uint64_t tot = 0; for (int i = 0; i < 256; i++) tot += s_mp_op[pl][i];
        n = snprintf(line, sizeof line, "[GSOPS] %s%s %u%%:", pn[pl], pl ? "" : "base",
                     (unsigned)(tot * 100ull / (s_mp_fetches ? s_mp_fetches : 1)));
        for (int t = 0; t < (pl ? 12 : 40) && tot; t++) {
            int best = 0; for (int i = 1; i < 256; i++) if (s_mp_op[pl][i] > s_mp_op[pl][best]) best = i;
            if (!s_mp_op[pl][best] || n > (int)sizeof line - 16) break;
            n += snprintf(line + n, sizeof line - n, " %02X:%.1f", best, s_mp_op[pl][best] * 100.0 / s_mp_fetches);
            s_mp_op[pl][best] = 0;
        }
        Debug::log("%s", line);
        memset(s_mp_op[pl], 0, sizeof s_mp_op[pl]);
    }
    s_mp_fetches = 0;
}
static inline void gs_mp(const uint8_t* base, zuint16 a, int k) {
    if (s_mp_on < 0) s_mp_on = getenv("PICOSPECCY_GSMEM") ? 1 : 0;
    if (!s_mp_on) return;
    uint32_t blk = 1024;
    if (base) {
        const uint8_t* p = base + (a & 0x1FFF);
        if (s_ngs_low_ram && p >= s_ngs_low_ram && p < s_ngs_low_ram + NGS_LOW_RAM_SIZE)
            blk = (uint32_t)(p - s_ngs_low_ram) >> 12;
        else if (s_gs_ram && p >= s_gs_ram && p < s_gs_ram + (s_ngs_ram_total - NGS_LOW_RAM_SIZE))
            blk = ((uint32_t)(p - s_gs_ram) + NGS_LOW_RAM_SIZE) >> 12;
    }
    if (blk > 1024) blk = 1024;
    s_mp_cnt[k][blk]++;
    if (k == 2) {
        s_mp_pc[a >> 8]++;
        const uint8_t op = gs_mem_raw_read(a);
        const uint8_t pl = s_mp_plane;
        s_mp_op[pl][op]++;
        s_mp_plane = pl ? 0 : op == 0xCB ? 1 : op == 0xED ? 2 : (op | 0x20) == 0xFD ? 3 : 0;
        if (++s_mp_fetches >= 16000000u) gs_mp_dump();
    }
}
#define GS_MP(base, a, k) gs_mp(base, a, k)
#else
#define GS_MP(base, a, k) ((void)0)
#endif

static __attribute__((noinline)) zuint8 __not_in_flash_func(gs_cb_read)(void* ctx, zuint16 address) {
    (void)ctx;
    const uint8_t* base = s_fetch_page[address >> 13];
    GS_MP(base, address, 0);
    if (base) {
        zuint8 v = base[address & 0x1FFF];
        // DAC latch — only for the 0x6000-0x7FFF page. Cheap test: page-id
        // bits 110 == 3, so check (address >> 13) == 3. Channel count: GS
        // always 4; NeoGS 4 or 8 per GSCFG0 (s_dac_mask 3/7).
        if ((address >> 13) == 3) {
            GS::reg_ch[(address >> 8) & s_dac_mask] = v;
        }
        return v;
    }
    // Banked PSRAM (sample data) — cache-backed.
    if (s_ngs) return gs_pc_read(s_bank_off[address >> 13] + (address & 0x1FFF));
    if (GS::reg_page == 0) return ROM_GS_M[address - 0x8000];
    if (gs_p1b3(address)) return s_gs_work_ram[address - 0xC000];  // alias of 0x4000-0x7FFF
    uint32_t off = (gs_map_addr(address) + 0x4000) & s_gs_ram_mask;
    return gs_pc_read(off);
}

// The 8 KB slot of the card's last write (gs_cb_write), counted beside the PC on every
// tick: a MOD player's mixing buffer is a data page the PC never visits, and its writes
// went to PSRAM - the store behind each one stalled the next access, 32 % of core1 in
// gs_cb_write's first bucket (hw 2026-11-20, LIMSHOWM, core1 PC profile).
extern "C" { volatile uint8_t s_wr_slot; }   // read by the NeoGS SRAM page cache sampler (GS::step); set by Z80_compat.h too
static __attribute__((noinline)) void __not_in_flash_func(gs_cb_write)(void* ctx, zuint16 address, zuint8 value) {
    (void)ctx;
    if (s_ngs) {
        uint8_t slot = address >> 13;
        uint8_t* p = s_write_page[slot];
        s_wr_slot = slot;
        GS_MP(p, address, 1);
        if (p) { p[address & 0x1FFF] = value; return; }
        uint32_t off = s_bank_woff[slot];
        if (off == NGS_BANK_NONE) return;  // ROM window / RAMRO-protected page 0
        off += address & 0x1FFF;
        if (s_gs_use_spi) {
            write8psram(s_gs_ram_base + off, value);
        } else {
            s_gs_ram[off] = value;
        }
        gs_pc_invalidate_line(off);
        return;
    }
    if (address < 0x4000) return;
    if (address < 0x8000) {
        s_gs_work_ram[address - 0x4000] = value;  // SRAM — no PSRAM latency
        return;
    }
    if (GS::reg_page == 0) return;
    if (gs_p1b3(address)) {           // alias of 0x4000-0x7FFF (see GS_WORK_RAM_OFF)
        s_gs_work_ram[address - 0xC000] = value;
        return;
    }
    uint32_t off = (gs_map_addr(address) + 0x4000) & s_gs_ram_mask;
    if (s_gs_use_spi) {
        write8psram(s_gs_ram_base + off, value);
    } else {
        s_gs_ram[off] = value;  // PSRAM — banked sample pages
    }
    gs_pc_invalidate_line(off);  // keep SRAM cache coherent
}

// ---------------------------------------------------------------
// NeoGS SRAM page cache (2026-11-04, TheLink's 16col dragon). With the card RAM
// in butter PSRAM every GS-Z80 fetch/read/write goes through the one XIP cache
// core0 also lives on, and an effect that renders into big card buffers keeps
// evicting the card's own code: hw log 2026-11-04 had the GS-Z80 at 21.0 of
// 24 MHz on the dragon (IDL -2 ms every frame, GS ring underruns = the audio
// damage, realFPS 46.4). The host profile of that scene: 97% of the card's
// opcode fetches and ~60% of its reads in TWO 16 KB physical pages (its code +
// tables in 0x2C000, its fixed 0x4000-0x7FFF work RAM = low 0xC000).
// So: up to NGS_SRAM_PAGES 16 KB SRAM copies of the hottest physical pages,
// picked from the card PC sampled on every card INT. A shadowed page IS the
// page: every pointer to it (window map, ZX-DMA, snapshot) goes through
// ngs_ram_ptr(); the butter copy is stale until the page is demoted (copied
// back). Promotion/demotion run on the card's own thread (core1, from the INT
// ack) and only with the ZX-DMA window closed — the one core0 path into card
// RAM. Butter-backed cards only (SPI PSRAM keeps its private line cache).
#ifndef NGS_SRAM_PAGES
#define NGS_SRAM_PAGES 3          // slots; the heap gives at most NGS_SH_HEAP_MAX, a lender (the eLeMeNt arena) all
#endif
#define NGS_SH_HEAP_MAX 2
#define NGS_SH_N        (NGS_SRAM_PAGES > 0 ? NGS_SRAM_PAGES : 1)
#define NGS_SH_PAGE     0x4000u
#define NGS_SH_SAMPLES  8192u          // card INTs per decision (~0.22 s at 37.5 kHz)
static GS_OVL_BSS uint8_t*  s_sh_buf[NGS_SH_N];   // SRAM copies (heap), null = feature off
static GS_OVL_BSS uint16_t  s_sh_page[NGS_SH_N];  // physical 16 KB page + 1, 0 = free
static GS_OVL_BSS uint16_t  s_slot_pg[8];         // page + 1 behind each 8 KB slot, 0 = ROM/none
// Card PC samples per physical page, taken AT SAMPLE TIME (the 0x8000-0xFFFF
// windows are re-paged constantly, so a per-slot count folded later would credit
// the wrong page). 8 entries; a new page takes the emptiest.
static GS_OVL_BSS uint16_t  s_hot_pg[8];
static GS_OVL_BSS uint16_t  s_hot_hits[8];
static GS_OVL_BSS uint16_t  s_sh_samples;

static inline uint8_t* ngs_butter_ptr(uint32_t phys) {
    return phys < NGS_LOW_RAM_SIZE ? s_ngs_low_ram + phys : s_gs_ram + (phys - NGS_LOW_RAM_SIZE);
}
// Card-physical RAM address -> the byte that IS that address right now.
static inline uint8_t* ngs_ram_ptr(uint32_t phys) {
    const uint16_t pg = (uint16_t)((phys >> 14) + 1);
    for (int k = 0; k < NGS_SH_N; k++)
        if (s_sh_page[k] == pg) return s_sh_buf[k] + (phys & (NGS_SH_PAGE - 1));
    return ngs_butter_ptr(phys);
}

// =================================================================
// NeoGS ZX-DMA — DMA module 1 (fpga/current/dma/dma_zx.v, docs/dma_zx_doc.txt)
//
// The card writes DMA_MOD=1, a 22-bit linear RAM address into DMA_HAD/MAD/LAD
// (#1C/#1D/#1E) and DMA_CST b7=1 (#1F); from then on every ZX access to the
// host's own 0x0000-0x3FFF area is turned by the FPGA into one card-RAM access
// at that address, post-incrementing it. That is how demos blast hundreds of KB
// into the card at LDIR speed instead of one byte per #B3/#BB handshake.
//
// Two documented asymmetries, both load-bearing:
//   * READ needs ROM actually paged at 0x0000-0x3FFF on the host (the FPGA
//     gates the DMA cycle on CSROM) and the FIRST byte read is garbage — it is
//     the pipeline latch, the byte at the programmed address arrives second.
//   * WRITE needs no priming byte and happens regardless of what the host has
//     paged there: the byte lands in card RAM *and* in the host's own RAM if
//     that window is RAM ("это стоит иметь в виду эмуляторщикам" — the NedoPC
//     test program relies on exactly that to verify itself).
//
// Called from MemESP::readbyte/writebyte on core0 while the GS-Z80 runs on
// core1, i.e. the same unsynchronised-but-byte-atomic sharing the rest of the
// card RAM already has (real hardware arbitrates with waits instead).
// g_ngs_zxdma is the hot-path gate: 0 whenever the window is closed.
volatile uint8_t g_ngs_zxdma = 0;
extern void ts_fastmem_recalc();

static inline void ngs_zxdma_gate() {
    g_ngs_zxdma = (s_ngs && GS::enabled && s_ngs_dma_mod == 1 && (s_ngs_dma_cst & 0x80)) ? 1 : 0;
    ts_fastmem_recalc();   // TS-Conf fast memory path must see the window open/close (TsFastMem.h)
}

// Both of these run on core0. They deliberately BYPASS the private 64-byte
// SRAM cache (gs_pc_read), which is core1-only by construction: its FIFO
// eviction and the (s_pc_last_line, s_pc_last_buf) memo pair are unsynchronised,
// so a second producer could hand core1 a line tag paired with another line's
// buffer. Butter PSRAM is memory-mapped anyway; SPI PSRAM has its own cross-core
// spinlock in psram_spi. The write path still has to invalidate on SPI, because
// there core1 DOES read banked pages through that cache.
// ngs_ram_ptr: the SRAM copy when the card keeps that page hot (see the NeoGS
// SRAM page cache above ngs_map_half16) — the butter bytes are stale then.
static uint8_t __not_in_flash_func(ngs_dma_peek)(uint32_t phys) {
    phys &= s_ngs_ram_total - 1;
    if (s_gs_use_spi && phys >= NGS_LOW_RAM_SIZE)
        return read8psram(s_gs_ram_base + (phys - NGS_LOW_RAM_SIZE));
    return *ngs_ram_ptr(phys);
}

static void __not_in_flash_func(ngs_dma_poke)(uint32_t phys, uint8_t v) {
    phys &= s_ngs_ram_total - 1;
    if (s_gs_use_spi && phys >= NGS_LOW_RAM_SIZE) {
        uint32_t off = phys - NGS_LOW_RAM_SIZE;
        write8psram(s_gs_ram_base + off, v);
        gs_pc_invalidate_line(off);
        return;
    }
    *ngs_ram_ptr(phys) = v;   // pointer-backed for core1 too — no cache to sync
}

NGS_OVL_CODE uint8_t GS::zxDmaRead() {
    uint8_t v = s_ngs_dma_pre;                    // pipeline latch (first read = junk)
    s_ngs_dma_pre = ngs_dma_peek(s_ngs_dma_pos);
    s_ngs_dma_pos = (s_ngs_dma_pos + 1) & 0x3FFFFFu;
    s_ngs_dma_rd++;
    return v;
}

NGS_OVL_CODE void GS::zxDmaWrite(uint8_t data) {
    ngs_dma_poke(s_ngs_dma_pos, data);
    s_ngs_dma_pos = (s_ngs_dma_pos + 1) & 0x3FFFFFu;
    s_ngs_dma_wr++;
}

// =================================================================
// Shared ZX-interface port bodies. GS and NeoGS have identical
// ZXCMD/ZXDATRD/ZXDATWR/CLRCBIT semantics (ports 0x01r/0x02r/0x03w/0x05);
// the helpers hold the single copy so the subtle FIFO/latch fixes below
// can never diverge between the two modes.
// =================================================================

// Drain one command from cmd FIFO. D0 is NOT cleared here —
// real hardware clears it only when the firmware acks via
// IN/OUT 0x05, after the command is processed. ZPlayer polls
// D0=0 as the signal that the response is ready; clearing D0
// on read (before processing) breaks GS detection.
// D7 is one flag shared by both directions, so every place that clears it must
// agree on when "nothing is pending" is true. Getting this wrong in only one of
// the three sites is invisible until a command both takes parameters AND
// returns data — NAMELNG does exactly that (two parameter bytes, then a
// 256-byte name), and the card reading its parameter would clear the flag that
// belonged to a queued reply byte, stranding the host in WN.
static inline bool gs_hs_idle() {
    return gs_g2h_empty() && (s_host_fifo_w == s_host_fifo_r);
}

// Clear D7, then re-check. "Is anything pending?" and "clear the flag" are two
// operations on two cores, and the producers publish their byte BEFORE raising
// the flag (gsio_out_data: store, __dmb, set; hostWriteB3 likewise). So a byte
// that lands between the idle test and the clear loses its announcement and is
// never collected — the queue holds it, D7 says nothing is there, and both
// sides wait. Restoring the flag is safe and idempotent: the producer sets it
// too, and a byte that arrives after the re-check keeps its own set.
//
// hw 2026-08-07, TheLink: ring ends `... N40 W0F R0F N40 W90` with st=01 — the
// host took 0x0F, the card answered the next NMI with 0x90 inside that window,
// and the host's trailing clear wiped 0x90's flag. The ZX then sat at 798D
// waiting for a D7 that had been erased, the card at 0x59C5 waiting for the
// command that wait would have produced. The comment above gs_status_or has
// described this exact shape since the NPL GET_RZN fix — that one was closed by
// claiming the byte in a single {flag,byte} exchange, which the 512-byte queue
// path does not do.
static void gs_d7_clear_recheck() {
    gs_status_and(&GS::reg_status, ~0x80u);
    __dmb();
    if (!gs_hs_idle()) gs_status_or(&GS::reg_status, 0x80u);
}

// The card's own data_bit for the reply direction, with the RTL clearing
// rule: set by the card's OUT(03), cleared by ANY card read of port 02 and
// tracking undelivered replies as the host drains them. fw 1.11 RELIES on
// that rule to self-clean: COM38_/COM3E answer the host and then immediately
// execute a dummy `IN A,(ZXDATRD)` purely to drop their own data_bit
// (main_ngs.asm), so the unread reply cannot poison LOAD's D7-checked stream
// receiver. Our shared-flag model kept D7 up through the g2h queue instead
// (FH1 never reads replies), the self-clean was defeated, and LOAD ingested
// s_p02_latch peeks as REAL stream bytes at full card speed whenever the
// FIFO ran empty mid-stream — CURADR raced to ~10 MB (dump 2026-08-10:
// 0x9FC080), LOAD's unguarded RAMPG[E] page-table walk read fill bytes as
// page numbers (CPAGE fixpoint, mpag=7F) and the stream flooded the fw's
// own work RAM. The FH1/COMTR4GS killer; this bit is the hw-confirmed cure
// (both play with it, 2026-08-10). Card-visible D7 = "host bytes queued" OR
// this bit; D0 and every pop path stay RAW — gating them broke ZP4/NPL/NEO8.
static volatile uint8_t s_card_reply_bit = 0;

// NeoGS, HOST view of D7 only (zxbus.v: "ZX reads #B3 -> clear", whatever the card
// still holds). Our host->card FIFO keeps reg_status D7 up while a host byte is
// unread — the card's pop path and ngs_card_status() need that — so a host that
// reads #B3 while only its OWN unread byte is pending used to see D7 stay 1. Dune II
// for the ZX-Evo (gs_probe, v1.1.0) checks exactly this: 8 rounds of IN #B3 -> D7
// must be 0, OUT #B3 -> D7 must be 1, else "no card". Set by that read, cleared by
// the next host #B3 write or card reply (both raise the flag on hardware); read
// only by hostReadBB. The card side is untouched.
static volatile uint8_t s_host_d7_off = 0;

// NeoGS get-and-set commands (fw 1.11 COM45/46/47 and kin): `OUT (ZXDATWR),old`
// then `IN A,(ZXDATRD)` for the new value, which the host sent BEFORE the
// command. On hardware that read clears data_bit and the next card write
// overwrites the latch, so the old value is gone unless read at once. Our
// 512-byte g2h queue kept it — D7 stayed up and Dune II's gs_wdat waited out
// its 12 s timeout at every one (hw 2026-10-02, `cmd=45 st=80 b3=0`), and a
// later answer ($38's handle) would have been read from behind it. Narrow
// rule: when the card's read takes the host's LAST queued byte and a reply was
// produced AFTER that byte was written (s_h2c_tag = s_g2h_w at the write), the
// replies queued so far are dead; core0 drops them (ngs_g2h_purge_dead) and
// keeps the newest as the latch. A ping-pong host (NPL GET_LNG, ZP4) writes
// only after reading the replies, so its tag covers them and nothing dies.
static volatile uint32_t s_h2c_tag  = 0;   // core0: s_g2h_w at the last #B3 write
static volatile uint32_t s_g2h_dead = 0;   // core1: g2h bytes below this are dead

// Card-side status polls (ZXSTAT / #0A / #0B). The ONLY honest way to tell a
// ROTTING host byte from one the card will legitimately come back for is
// whether the card is sitting in a poll loop or off doing real work: a card
// spinning on ZXSTAT is answering nothing and will never drain the byte, while
// a card inside a multi-hundred-millisecond SD/FAT operation polls exactly
// zero times and WILL read the byte the moment it returns. See the rot-flush
// in hostReadBB, which is gated on this (NPL track-switch regression).
static volatile uint32_t s_zxstat_polls = 0;
// s_zxstat_polls at the card's last OUT (03). A card read of port 02 with NO
// status poll since then is the fw's self-clean (get-and-set commands COM32/33,
// COM45-47, COM38_): on hardware that read clears data_bit and the reply is
// never meant to be waited for, only read from the latch (see s_g2h_dead).
// A reply the host must collect is always followed by a poll loop (WDN/OPROS).
static volatile uint32_t s_polls_at_reply = 0;

static inline uint8_t __not_in_flash_func(ngs_card_status)() {
    s_zxstat_polls++;
    uint8_t st = GS::reg_status;
    if ((st & 0x80) && s_host_fifo_r == s_host_fifo_w && !s_card_reply_bit)
        st &= ~0x80u;
    return st;
}

static inline uint8_t __not_in_flash_func(gsio_in_cmd)() {
    uint8_t v;
    s_cmd_reads++;
    uint32_t r = s_cmd_fifo_r;
    uint32_t w = s_cmd_fifo_w;
    __dmb();
    if (r != w) {
        v = s_cmd_fifo[r & GS_CMD_FIFO_MASK];
        s_cmd_fifo_r = r + 1;
    } else {
        v = GS::reg_command;
    }
    gs_trace_gs(TR_IN01, v, GS::reg_status);
    return v;
}

// Real GS port 0x02 is a single-byte latch, not a stream. ROM's
// idle/drain at 0x02C2 reads it unconditionally even when only
// D0 (CMD) is pending, then uses S flag from the prior status
// AND-mask to decide whether the read was valid data or just a
// stale latch peek. So: drain (advance read pointer) ONLY when
// D7=1 (host actually wrote something). When D7=0, return the
// last value (or 0xFF) WITHOUT consuming — matches hardware
// latch behavior and prevents losing the byte that the next
// CMD handler is about to read.
//
// Without this, ZP4's "B3w X; BBw CMD" pattern loses X to the
// idle-drain IN(02) at 0x02C2, and the CMD handler reads stale
// FIFO content, scrambling write addresses (CMD 0x18/0x19/0x1B).
static uint8_t s_p02_latch = 0xFF;
static inline uint8_t __not_in_flash_func(gsio_in_data)() {
    uint8_t v;
    // Any card read of port 02 clears the reply data_bit (RTL rule) — this
    // is the fw's own self-clean after answering, see s_card_reply_bit.
    if (s_ngs) s_card_reply_bit = 0;
    if (GS::reg_status & 0x80u) {
        uint32_t r = s_host_fifo_r;
        uint32_t w = s_host_fifo_w;
        __dmb();
        if (r != w) {
            v = s_host_fifo[r & GS_HOST_FIFO_MASK];
            s_host_fifo_r = r + 1;
            s_h2c_pops++;
            s_p02_latch = v;
            // NOTE: the RTL says a card read of #02 clears data_bit
            // unconditionally, and an earlier version of this enforced that
            // (plus dropping the card->host queue with it). That rule and our
            // 512-byte queue are INCOMPATIBLE — the queue exists precisely
            // because the two CPUs are not co-scheduled, and hardware has no
            // queue to invalidate. Enforcing it broke ZP4's module load
            // (hw 2026-08-07: detect fine, mods never arrive). The queue wins;
            // NPL needs it. Keep the flag tied to "anything still pending".
            if (s_ngs && (r + 1) == w && s_g2h_w != s_h2c_tag && !gs_g2h_empty() &&
                s_zxstat_polls == s_polls_at_reply)
                s_g2h_dead = s_g2h_w;   // get-and-set: see s_g2h_dead
            if ((r + 1) == w && (!s_ngs || gs_g2h_empty())) {
                gs_d7_clear_recheck();
            }
        } else {
            // D7 said data ready but the host FIFO is empty: this is the
            // firmware's unconditional idle drain (GS ROM 0x02C2 reads port 2
            // every pass), and D7 is up because the CARD has an answer waiting,
            // not because the host wrote anything. Consume nothing and leave
            // both the flag and the queue alone — clearing here would throw
            // away a live reply before the host, which only runs while core0 is
            // executing a frame, ever gets to read it (hw 2026-08-07: doing
            // that took the demo back to a black screen at startup).
            v = s_p02_latch;
            // ...unless the read follows the card's own reply with no status
            // poll in between: COM32/COM33 (`OUT (ZXDATWR),MODUL / IN (ZXDATRD)`,
            // no host argument) self-clean exactly like this, and Dune II's next
            // gs_wdat waited for a D7 that never fell (hw 2026-10-02, cmd=32 st=80).
            if (s_ngs && !gs_g2h_empty() && s_zxstat_polls == s_polls_at_reply)
                s_g2h_dead = s_g2h_w;
            if (s_ngs) { if (gs_g2h_empty()) gs_d7_clear_recheck(); }
            else       gs_status_and(&GS::reg_status, ~0x80u);
        }
    } else {
        // D7=0: idle drain peek. Return last latched byte without
        // consuming. ROM's 0x02C2 will discard via JP P,0x0295.
        v = s_p02_latch;
    }
    gs_hs('D', v, GS::reg_status);
    gs_trace_gs(TR_IN02, v, GS::reg_status);
    return v;
}

// GS firmware reads its own output register. Per UnrealSpeccy:
// stores 0xFF so a stale response isn't re-returned to ZX host.
// Does NOT set D7 — that would falsely signal "response ready"
// to the host when GS is just reading its own register.
static inline uint8_t __not_in_flash_func(gsio_in_selfdata)() {
    GS::reg_data_gs = 0xFF;
    return 0xFF;
}

// ZXDATWR: publish a byte for the host and raise D7.
static inline void __not_in_flash_func(gsio_out_data)(zuint8 value) {
    GS::reg_data_gs = value;
    if (s_ngs) {
        s_card_reply_bit = 1;   // card-side data_bit: reply outstanding
        uint32_t w = s_g2h_w;
        // Overflow can only mean the host has stopped reading entirely; dropping
        // anything desynchronises the transfer either way, so keep the oldest
        // (the bytes the host is about to ask for) and discard the newest.
        if (w - s_g2h_r >= GS_G2H_SIZE) { gs_hs('!', value, GS::reg_status); return; }
        s_g2h_buf[w & GS_G2H_MASK] = value;
        __dmb();
        s_g2h_w = w + 1;
        s_polls_at_reply = s_zxstat_polls;
    }
    gs_hs('W', value, GS::reg_status);
    __dmb();  // data must be visible to core0 before setting D7
    s_host_d7_off = 0;   // a reply raises the flag for the host again
    gs_status_or(&GS::reg_status, 0x80u);
}

#if NGS_TRACE
// NPL's own state block (play_on_ngs.a80: INIT_VAR 0x4168), which lives in the
// card's fixed 0x4000-0x7FFF window and is therefore directly readable here.
// The handshake turned out healthy while the player still did nothing, so what
// matters now is what the player thinks its state IS: flags (bit B_PLAY_STOP
// gates PLAYMP3 entirely), status, the file count and the current index.
void gs_dbg_npl_vars(char* out, int cap) {
    if (!s_ngs || !s_gs_work_ram) { if (cap) out[0] = 0; return; }
    const uint8_t* v = s_gs_work_ram + (0x4168 - 0x4000);
    snprintf(out, cap,
             "flags=%02X st=%02X vts=%02X%02X cnt=%u num=%u ftype=%02X chip=%02X tmo=%u",
             v[0x00], v[0x01], v[0x03], v[0x02],
             (unsigned)(v[0x06] | (v[0x07] << 8)),
             (unsigned)(v[0x08] | (v[0x09] << 8)),
             v[0x1D], v[0x1C],
             (unsigned)(v[0x16] | (v[0x17] << 8)));
}
#endif  // NGS_TRACE

static inline void __not_in_flash_func(gsio_clr_cbit)() {
    gs_hs('K', 0, GS::reg_status);
    s_cmd_acks++;
    gs_status_and(&GS::reg_status, ~0x01u);
    // Re-raising D0 for a command still sitting unread in the FIFO is an
    // emulator crutch, not hardware — see the stale-command flush in
    // hostReadBB, which is what bounds it. It is load-bearing: our card drains
    // a burst far more slowly than a real 20 MHz one, so commands hardware
    // would have collapsed into its single latch pile up here (FH1's cmd/data
    // pairs, hw-tested). Nothing here may become conditional on how the card
    // acknowledged: an ack with nothing read is perfectly legal and both
    // FH1 and NEO8 do it (hw 2026-08-11, twice).
    if (s_cmd_fifo_r != s_cmd_fifo_w) {
        gs_status_or(&GS::reg_status, 0x01u);
    }
}

// Data-port ack (OUT 0x02) — only clear D7 if data FIFO empty.
static inline void __not_in_flash_func(gsio_ack_data)() {
    if (s_host_fifo_r == s_host_fifo_w && (!s_ngs || gs_g2h_empty())) {
        gs_status_and(&GS::reg_status, ~0x80u);
    }
}

// DAMNPORT1/2 (#0A/#0B) — the two ports whose only job is to force a value into
// the shared handshake flags. ports.inc says "sets data bit to the inverse of
// bit 0 into MPAG port"; the RTL says something else, and the question was
// settled (2026-08-09) by checking EVERY bitstream in the tslabs/neogs mirror:
// fpgaC_release (2007, the first release), D, E, F and current all compute the
// bit from the internal 16K page register for 0x8000+, which every revision
// builds from MPAG pre-shifted LEFT one bit:
//
//   assign port0a_wrrd = (a==DAMNPORT1 && (port_wr||port_rd));   // BOTH ways
//   mode_pg2 <= mode_expag ? {din[6:0], din[7]}   // MPAG (#00) write
//                          : {din[6:0], 1'b0};
//   mode_pg2 <= din;                              // PG2 (#22) write, current rev only
//   data_bit_output <= ~mode_pg2[0];              // #0A read or write
//
// (revisions C-F name the register mode_pg0 and make it 7 bits — same shift,
// same bit 0). So the value forced into data_bit is: always SET in normal
// paging (bit 0 of the shifted register is tied to 0); ~MPAG bit 7 in EXPAG
// (the LSB of the 8-bit extended page number); ~PG2 bit 0 after a #22 write.
// No NeoGS bitstream ever implemented ports.inc's wording — that sentence
// describes the original 1994 GS these ports were cloned from ("made just
// because they were on the original GS"), not the FPGA. Nor was any firmware
// "written against" the doc: fw source (tslabs/neogs z80/main_rom) defines
// DPORT1/2 and never references them, and NPL's card side never touches them
// either — the only path that reaches #0A at all is fw command 0x10 ("OUT to
// any port") driven by a ZX program. Hence RTL semantics below, tracked by the
// s_ngs_pg2_b0 latch, updated exactly where the RTL rewrites mode_pg2 (MPAG
// and PG2 writes — an EXPAG toggle alone does NOT retroactively move it).
//
// #0B is the same shape for the command bit, sourced NON-inverted from bit 5
// of the last write to port #09 (VOL4) — `port09_bit5` in the RTL; on this
// one ports.inc agrees.
static inline void __not_in_flash_func(ngs_damnport1)() {
    if (!s_ngs_pg2_b0) gs_status_or(&GS::reg_status, 0x80u);
    else               gs_status_and(&GS::reg_status, ~0x80u);
}

static inline void __not_in_flash_func(ngs_damnport2)() {
    if ((GS::reg_vol[3] >> 5) & 0x01) gs_status_or(&GS::reg_status, 0x01u);
    else                              gs_status_and(&GS::reg_status, 0xFEu);
}

static zuint8 ngs_cb_in(void* ctx, zuint16 port);
static void   ngs_cb_out(void* ctx, zuint16 port, zuint8 value);

static zuint8 __not_in_flash_func(gs_cb_in)(void* ctx, zuint16 port) {
    if (s_ngs) return ngs_cb_in(ctx, port);
    (void)ctx;
    uint8_t p = port & 0x0F;
    uint8_t v;
    switch (p) {
        case 0x01:
            v = gsio_in_cmd();
            break;
        case 0x02:
            v = gsio_in_data();
            break;
        case 0x03:
            v = gsio_in_selfdata();
            break;
        case 0x04: {
            v = GS::reg_status;
            s_zxstat_polls++;   // liveness for the stale-command flush; the
                                // NeoGS twin of this counts in ngs_card_status
            uint16_t pc = Z80_PC(s_cpu);
            GS_PERF(s_perf_p04_total++);
            GS_PERF(if (pc == s_perf_p04_pc) s_perf_p04_spin++);
            GS_PERF(s_perf_p04_pc = pc);
            // Two IN A,(04) in main idle loop. PC already advanced by 2:
            // 0x026E → PC=0x0270 (early-exit path when work_ram[0x4084]=0)
            // 0x027F → PC=0x0281 (steady-state path, always reached after C000)
            // Either means C000 init is done and work_ram dispatch table ready.
            if (pc == 0x0270 || pc == 0x0281) s_fw_idle_polls++;
            if (!g_gs_main_loop && !s_ngs_grst_pending && (pc == 0x0270 || pc == 0x0281)) {
                g_gs_main_loop = true;
                gs_trace_gs(TR_MAIN, 0, GS::reg_status);
#ifdef GS_DEBUG_TRACE
                s_trace_dump_pending = true;
#endif
            }
            break;
        }
        case 0x05:
            gsio_clr_cbit();
            v = 0xFF;
            gs_trace_gs(TR_IN05, 0, GS::reg_status);
            break;
        case 0x0A:
            v = GS::reg_status;
            gs_status_and(&GS::reg_status, 0x7Fu);
            if (GS::reg_page & 0x01) gs_status_or(&GS::reg_status, 0x80u);
            break;
        case 0x0B:
            v = GS::reg_status;
            gs_status_and(&GS::reg_status, 0xFEu);
            if ((GS::reg_vol[0] >> 5) & 0x01) gs_status_or(&GS::reg_status, 0x01u);
            break;
        default:
            v = 0xFF; break;
    }
    return v;
}

static void __not_in_flash_func(gs_cb_out)(void* ctx, zuint16 port, zuint8 value) {
    if (s_ngs) { ngs_cb_out(ctx, port, value); return; }
    (void)ctx;
    uint8_t p = port & 0x0F;
    switch (p) {
        case 0x00:
            GS::reg_page = value & 0x3F;
            return;
        case 0x02:
            gsio_ack_data();
            gs_trace_gs(TR_OUT02, value, GS::reg_status);
            return;
        case 0x03: {
            gsio_out_data(value);
            // Boot health indicator: the firmware reports its RAM-test result
            // (number of good 32 KB pages) with the OUT (3),A at ROM 0x025E
            // (callback PC = 0x0260). Must be 63 on 2 MB — anything less
            // means PSRAM access corruption (see gs_spi_tcem_read_glitch
            // memory: cross-core psram_spi races caused a 1..57 lottery).
            // One log line per GS reset, ~2 ms core1 stall — harmless.
            if (Z80_PC(s_cpu) == 0x0260) {
                Debug::log("GS: RAM test found %u pages (of 63)", (unsigned)value);
            }
            bool first_main = false;
            if (s_gs_booted && !g_gs_main_loop && !s_ngs_grst_pending) {
                // Second OUT(03) = C000 init done, command dispatch ready.
                g_gs_main_loop = true;
                first_main = true;
            }
            bool first_boot = !s_gs_booted;
            s_gs_booted = true;
            gs_trace_gs(TR_OUT03, value, GS::reg_status);
            if (first_boot) gs_trace_gs(TR_BOOT, 0, GS::reg_status);
            if (first_main) {
                gs_trace_gs(TR_MAIN, 0, GS::reg_status);
#ifdef GS_DEBUG_TRACE
                s_trace_dump_pending = true;  // auto-dump on first MAIN
#endif
            }
            return;
        }
        case 0x05:
            gsio_clr_cbit();
            gs_trace_gs(TR_OUT05, 0, GS::reg_status);
            return;
        case 0x06: GS::reg_vol[0] = value & 0x3F; return;
        case 0x07: GS::reg_vol[1] = value & 0x3F; return;
        case 0x08: GS::reg_vol[2] = value & 0x3F; return;
        case 0x09: GS::reg_vol[3] = value & 0x3F; return;
        default:
            return;
    }
}

// =================================================================
// NeoGS: memory mapping, clock, ports
// =================================================================

// Z80 clock from GSCFG0 CKSEL bits (b5:b4): {1,1}=10, {0,1}=12, {1,0}=20,
// {0,0}=24 MHz (ports.inc C_10MHZ..C_24MHZ). Index below = (cfg0>>4)&3.
static const uint32_t NGS_CLOCK_TABLE[4] = {24000000, 12000000, 20000000, 10000000};

// Config::ngs_clock: 0 = follow the firmware's CKSEL pick, 1..4 = force one of
// the four rates the hardware offers. Forcing is not a fudge factor — the card
// really can be clocked down, and the INT divider below keeps the DAC at
// GS_INT_HZ either way, so only the firmware's T-state budget per sample
// changes. What it buys us is a target core1 can actually sustain: at ~21
// RP2350 cycles per emulated T-state, 24 MHz saturates core1 at 504 MHz and is
// unreachable at 378. The firmware still reads back whatever it wrote to
// GSCFG0 (port 0x0F is a plain memory cell), so nothing in it observes the
// override — it simply behaves like a card that is slower than it assumes.
static const uint32_t NGS_CLOCK_FORCED[5] = {
    0, 24000000, 20000000, 12000000, 10000000
};

static void ngs_apply_clock() {
    uint8_t sel = Config::ngs_clock <= 4 ? Config::ngs_clock : 0;
    GS_CLOCK_HZ   = sel ? NGS_CLOCK_FORCED[sel]
                        : NGS_CLOCK_TABLE[(s_ngs_cfg0 >> 4) & 3];
    GS_INT_PERIOD = (GS_CLOCK_HZ + GS_INT_HZ / 2) / GS_INT_HZ;
    gs_derive_clock_consts();
}

// Resolve one 8 KB slot of the 512 KB flash ROM; unpopulated chunks read 0xFF.
static inline const uint8_t* ngs_rom_slot(uint32_t phys) {
    phys &= 0x7FFFF;
    const uint8_t* c = NGS_ROM_CHUNK[phys >> 13];
    return c ? c : s_ngs_blank;
}

// Map one 16 KB half-page (two slots starting at `slot`) of the 0x8000-0xFFFF
// window to ROM or RAM. RAM physical addresses wrap at the installed size —
// that's what lets fw 1.11 size the memory (512K/2M/4M) by writing high pages
// and checking for aliasing.
static NGS_OVL_CODE __attribute__((noinline)) void ngs_map_half16(int slot, uint32_t page, uint32_t half,
                                                bool rom, bool ramro) {
    for (int i = 0; i < 2; i++) {
        uint32_t phys = page * 0x8000u + half * 0x4000u + (uint32_t)i * 0x2000u;
        s_slot_pg[slot + i] = 0;
        if (rom) {
            s_fetch_page[slot + i] = ngs_rom_slot(phys);
            s_write_page[slot + i] = nullptr;
            s_bank_woff[slot + i]  = NGS_BANK_NONE;
        } else {
            phys &= s_ngs_ram_total - 1;
            if (phys < NGS_LOW_RAM_SIZE) {
                // Physical pages 0+1 are pointer-backed (this also gives the
                // documented aliasing with the fixed 0x4000-0x7FFF region).
                bool ro = ramro && phys < 0x8000;  // RAMRO protects big page 0
                uint8_t* p = ngs_ram_ptr(phys);
                s_fetch_page[slot + i] = p;
                s_write_page[slot + i] = ro ? nullptr : p;
                s_bank_woff[slot + i]  = NGS_BANK_NONE;
                s_slot_pg[slot + i]    = (uint16_t)((phys >> 14) + 1);
            } else {
                uint32_t boff = phys - NGS_LOW_RAM_SIZE;
                s_bank_off[slot + i]  = boff;
                s_bank_woff[slot + i] = boff;
                if (!s_gs_use_spi) {
                    // Butter PSRAM is memory-mapped (PSRAM_DATA, hardware QMI +
                    // XIP cache), so a banked page can be pointer-backed just
                    // like the low SRAM pages instead of going through the
                    // private 64-byte SRAM cache. That matters far more than it
                    // looks: NPL uploads its player into a high page and RUNS it
                    // there, so this is the OPCODE FETCH path, not just data —
                    // hw 2026-08-06 measured 3.36M gs_pc_read calls/s at 17.6M
                    // T/s, i.e. one per 5.2 T-states, which no data-read
                    // instruction can produce. Each one cost two calls plus the
                    // tag compare; pointer-backed it is a single load that the
                    // hardware XIP cache serves (the 99.99% hit rate on the
                    // private cache says the working set is tiny, so it will sit
                    // in the XIP cache too). The write path already stored
                    // straight through s_gs_ram[] here, so this only makes reads
                    // agree with writes — and with no reader left on the private
                    // cache for these pages, its coherency invalidate is moot.
                    // SPI PSRAM (MURM1) has no such window and keeps the cache.
                    uint8_t* p = ngs_ram_ptr(phys);   // SRAM copy when the page is hot
                    s_fetch_page[slot + i] = p;
                    s_write_page[slot + i] = p;
                    s_slot_pg[slot + i]    = (uint16_t)((phys >> 14) + 1);
                } else {
                    s_fetch_page[slot + i] = nullptr;
                    s_write_page[slot + i] = nullptr;
                }
            }
        }
    }
}

// Rebuild all 8 slots from NOROM/RAMRO/EXPAG + MPAG/MPAGEX. Called on writes
// to MPAG/MPAGEX/GSCFG0 (the firmware's mixer does this per channel per INT,
// so it must stay cheap) and from init/reset.
static NGS_OVL_CODE __attribute__((noinline)) void ngs_rebuild_map() {
    bool norom = s_ngs_cfg0 & 0x01;
    bool ramro = s_ngs_cfg0 & 0x02;
    bool expag = s_ngs_cfg0 & 0x08;
    // 0x0000-0x3FFF: first half of page 0 — ROM unless NOROM
    for (int s = 0; s < 2; s++) {
        uint32_t phys = (uint32_t)s * 0x2000u;
        if (norom) {
            uint8_t* p = ngs_ram_ptr(phys);
            s_fetch_page[s] = p;
            s_write_page[s] = ramro ? nullptr : p;
            s_slot_pg[s]    = 1;                 // physical 16 KB page 0
        } else {
            s_fetch_page[s] = ngs_rom_slot(phys);
            s_write_page[s] = nullptr;
            s_slot_pg[s]    = 0;
        }
        s_bank_woff[s] = NGS_BANK_NONE;
    }
    // 0x4000-0x7FFF: second half of RAM page 1, always mapped and writable
    for (int s = 2; s < 4; s++) {
        uint32_t phys = 0xC000u + (uint32_t)(s - 2) * 0x2000u;
        uint8_t* p = ngs_ram_ptr(phys);
        s_fetch_page[s] = p;
        s_write_page[s] = p;
        s_bank_woff[s]  = NGS_BANK_NONE;
        s_slot_pg[s]    = 4;                     // physical 16 KB page 3 (0xC000)
    }
    // 0x8000-0xFFFF: one 32 KB window (MPAG) or two 16 KB halves (EXPAG:
    // MPAG → 0x8000-0xBFFF, MPAGEX → 0xC000-0xFFFF). In EXPAG the 16 KB page
    // number is 8-bit with the port's D7 as its LSB: page = (port<<1) | D7
    // (GS_info "малая страница = xxxx xxxa", MAME neogs.cpp does the same) —
    // here expressed as big page (port & 0x7F) + half (port >> 7).
    if (!expag) {
        uint32_t page = norom ? (uint32_t)(s_ngs_mpag & 0x7F)
                              : (uint32_t)(s_ngs_mpag & 0x0F);  // 16 ROM pages
        ngs_map_half16(4, page, 0, !norom, ramro);
        ngs_map_half16(6, page, 1, !norom, ramro);
    } else {
        ngs_map_half16(4, s_ngs_mpag   & 0x7F, s_ngs_mpag   >> 7, !norom, ramro);
        ngs_map_half16(6, s_ngs_mpagex & 0x7F, s_ngs_mpagex >> 7, !norom, ramro);
    }
}

// NeoGS SRAM page cache: pick the hottest pages from the last NGS_SH_SAMPLES card
// PC samples (per 8 KB slot, folded onto physical 16 KB pages). A page is worth a
// slot at >= 1/8 of the samples; it displaces a cached page only when it has more
// than twice that page's samples (hysteresis — a copy is 2 x 16 KB of PSRAM
// traffic). Card thread only (core1 / the host emulator thread), from the INT ack.
// Flash-resident on purpose: ~4 calls a second.
static __attribute__((noinline)) void ngs_sh_rebalance() {
    s_sh_samples = 0;
    uint16_t pg[8], hits[8]; int n = 0;
    for (int s = 0; s < 8; s++) {
        if (s_hot_pg[s] && s_hot_hits[s]) { pg[n] = s_hot_pg[s]; hits[n] = s_hot_hits[s]; n++; }
        s_hot_pg[s] = 0; s_hot_hits[s] = 0;
    }
    // The ZX-DMA window is core0's only way into card RAM. Its READS are safe
    // across a move (both copies hold the same bytes while this thread copies),
    // a WRITE could land in the copy being abandoned — so pages move only when
    // core0 wrote nothing through the window for the whole sample period, and
    // the move is abandoned if a write slips in while it runs. TheLink keeps the
    // window open for whole effects, streaming card -> ZX only.
    static uint32_t s_sh_wr_seen = 0;
    const uint32_t wr0 = s_ngs_dma_wr;
    const bool quiet = !g_ngs_zxdma || wr0 == s_sh_wr_seen;
    s_sh_wr_seen = wr0;
    if (!quiet || !s_sh_buf[0]) return;
    bool changed = false;
    bool done[8] = {};
    bool keep[NGS_SH_N] = {};                             // chosen this pass: not a victim
    for (int round = 0; round < NGS_SH_N; round++) {
        int best = -1;
        for (int j = 0; j < n; j++)
            if (!done[j] && hits[j] >= NGS_SH_SAMPLES / 8 && (best < 0 || hits[j] > hits[best])) best = j;
        if (best < 0) break;
        done[best] = true;
        const uint16_t want = pg[best];
        const uint16_t wantHits = hits[best];
        int k = -1, victim = -1; uint32_t victimHits = 0xFFFFFFFFu;
        for (int i = 0; i < NGS_SH_N; i++) {
            if (!s_sh_buf[i]) continue;
            if (s_sh_page[i] == want) { k = i; break; }
            if (keep[i]) continue;
            uint32_t h = 0;                               // a free slot counts as 0 hits
            if (s_sh_page[i])
                for (int j = 0; j < n; j++) if (pg[j] == s_sh_page[i]) h = hits[j];
            if (h < victimHits) { victim = i; victimHits = h; }
        }
        if (k >= 0) { keep[k] = true; continue; }         // already cached
        if (victim < 0) break;                            // no slot left
        if (s_sh_page[victim] && victimHits * 2u >= wantHits) continue;
        keep[victim] = true;
        if (s_sh_page[victim]) {                          // demote: the copy goes home
            memcpy(ngs_butter_ptr((uint32_t)(s_sh_page[victim] - 1) << 14), s_sh_buf[victim], NGS_SH_PAGE);
            __dmb();
            s_sh_page[victim] = 0;
            changed = true;
        }
        memcpy(s_sh_buf[victim], ngs_butter_ptr((uint32_t)(want - 1) << 14), NGS_SH_PAGE);
        GS_PERF(Debug::log("NGS: page %u -> SRAM slot %d (%p), %u hits", (unsigned)(want - 1), victim, s_sh_buf[victim], (unsigned)wantHits));
        __dmb();                                          // bytes before the page number
        if (s_ngs_dma_wr != wr0) break;                   // core0 wrote meanwhile: stay in butter
        s_sh_page[victim] = want;
        changed = true;
    }
    if (changed) ngs_rebuild_map();
}

// Pages LENT by the eLeMeNt's HGFX arena (GS::shLend / shReclaim, 2026-11-20). The arena
// (57 KB of SRAM, ElmHgfx) holds HGFX's 8 bpp buffer rows only in those modes; in the
// pair frame (LIMSHOWM's HRXC) it sat idle while the card ran short of core1 time beside
// a 17-27 ms draw (GS 17-18 MHz of 20, cred at the cap, hw 2026-11-20). core0 posts the
// command, this core takes it at the top of the next pump (the pump lock held: the card
// is not stepping). A return moves every cached page home, under the same rule as
// ngs_sh_rebalance: not while core0 writes card RAM through the ZX-DMA window - core0
// asks again next frame.
static volatile uint8_t   s_lend_cmd;          // 1 adopt s_lend_ptr / s_lend_n, 2 give everything back
static uint8_t*           s_lend_ptr;
static uint32_t           s_lend_n;
static volatile uint8_t   s_lend_have;         // slots holding lent memory (core0 reads: 0 = free to reuse)
static uint8_t            s_sh_lent;           // bit k: s_sh_buf[k] is lent, not ours to free
static __attribute__((noinline)) void ngs_lend_service() {
    const uint8_t cmd = s_lend_cmd;
    if (cmd == 1) {
        if (!s_sh_buf[0] && s_lend_ptr) {        // only into an empty cache (never beside heap pages)
            uint32_t n = s_lend_n < (uint32_t)NGS_SH_N ? s_lend_n : (uint32_t)NGS_SH_N;
            for (uint32_t k = 0; k < n; k++) { s_sh_page[k] = 0; s_sh_buf[k] = s_lend_ptr + k * NGS_SH_PAGE; }
            s_sh_lent = (uint8_t)((1u << n) - 1);
            memset(s_hot_pg, 0, sizeof s_hot_pg); memset(s_hot_hits, 0, sizeof s_hot_hits); s_sh_samples = 0;
            s_lend_have = (uint8_t)n;
            Debug::log("NGS: lent cache pages %u x 16 KB at %p..%p", (unsigned)n, s_lend_ptr, s_lend_ptr + n * NGS_SH_PAGE);
        }
        __dmb();
        s_lend_cmd = 0;
        return;
    }
    if (cmd == 2) {
        static uint32_t s_wr_seen;
        const uint32_t wr0 = s_ngs_dma_wr;
        const bool quiet = !g_ngs_zxdma || wr0 == s_wr_seen;
        s_wr_seen = wr0;
        if (!quiet) return;                      // core0 is writing through the window: next pump
        bool changed = false;
        for (int k = 0; k < NGS_SH_N; k++) {
            if (!(s_sh_lent & (1u << k))) continue;
            if (s_sh_page[k]) {
                memcpy(ngs_butter_ptr((uint32_t)(s_sh_page[k] - 1) << 14), s_sh_buf[k], NGS_SH_PAGE);
                __dmb();
                s_sh_page[k] = 0;
                changed = true;
            }
        }
        if (changed) ngs_rebuild_map();
        __dmb();
        for (int k = 0; k < NGS_SH_N; k++) if (s_sh_lent & (1u << k)) s_sh_buf[k] = nullptr;
        s_sh_lent = 0;
        __dmb();
        s_lend_have = 0;
        s_lend_cmd = 0;
    }
}
void GS::shLend(uint8_t* p, uint32_t bytes) {
    if (!enabled || !s_ngs || s_gs_use_spi || s_lend_have || s_lend_cmd || !p) return;
    s_lend_ptr = p;
    s_lend_n = bytes / NGS_SH_PAGE;
    if (!s_lend_n) return;
    __dmb();
    s_lend_cmd = 1;
}
void GS::shReclaim() {
    if (!enabled) { s_lend_have = 0; s_lend_cmd = 0; return; }   // no pump runs: nothing uses them
    if (s_lend_have || s_lend_cmd == 1) s_lend_cmd = 2;
}
bool GS::shLent() { return enabled && (s_lend_have != 0 || s_lend_cmd != 0); }

// ---------------------------------------------------------------
// Minimal VS1011 MP3-decoder model — just enough for players to believe a
// decoder is fitted and keep running (audio is discarded; real MP3 decode is
// out of scope). NPL's internal player hardware-resets the chip and then
// POLLS SSTAT B_MDDRQ until the decoder is ready — a 0-stub wedges it (and
// with it the whole NGS mailbox). So: MDDRQ is always 1 (we're an infinitely
// fast bit bucket) and the SCI control interface (MC_SEND/MC_READ, NCS in
// SCTRL b1) implements the register file: STATUS identifies a VS1011,
// DECODE_TIME advances with the MP3 byte stream at a nominal 128 kbit/s.
// ---------------------------------------------------------------
static NGS_OVL_BSS uint16_t s_mp3_reg[16];
static uint8_t  s_mp3_sci[2];      // op, addr of the current SCI frame
static int      s_mp3_sci_idx = 0;
static uint8_t  s_mp3_rx = 0xFF;   // byte "received" during the last MC_SEND
static uint32_t s_mp3_md_bytes = 0;

// SS_VER, the decoder-version field of SCI_STATUS (reg 1). The encoding is
// the VS10xx one: 0 = VS1001, 1 = VS1011, 2 = VS1002, 3 = VS1003, 4 = VS1053,
// 5 = VS1033, 6 = VS1063, 7 = VS1103. We model a VS1011 (the MA8201A module),
// so 1 — this used to be 2, which is VS1002.
//
// It is not a cosmetic field. Neo Player Light indexes its per-chip table of
// playable extensions with exactly (low byte of SCI_STATUS & 0xF0) >> 4
// (RTYPEVS in play_on_ngs.a80 → F_EXT in fat_on_ngs.a80), and the entries for
// the chips it does not support — 2, 5 and 7 — are NULL POINTERS. Reporting 2
// therefore gave it an empty extension list: its directory scan walked the
// whole card correctly (5538 sector reads in the hw trace), matched nothing,
// and reported "Found files: 0" (hw 2026-08-06, r188 sources).
static constexpr uint16_t NGS_VS_SS_VER = 0x0010;   // SS_VER = 1 → VS1011

static void ngs_mp3_reset() {
    memset(s_mp3_reg, 0, sizeof(s_mp3_reg));
    s_mp3_reg[1] = NGS_VS_SS_VER;
    s_mp3_sci_idx = 0;
    s_mp3_rx = 0xFF;
    s_mp3_md_bytes = 0;
}

static uint16_t ngs_mp3_read_reg(uint8_t addr) {
    if (addr == 1) {
        // SS_VER is read-only on the real chip. We keep the whole 16-bit
        // register in one slot, so a guest writing SCI_STATUS (SS_AVOL, the
        // analog-powerdown bits) would otherwise wipe the version field and
        // resurrect the bug above at run time.
        return (uint16_t)((s_mp3_reg[1] & ~0x00F0u) | NGS_VS_SS_VER);
    }
    if (addr == 8 || addr == 9) {
        // SCI_HDAT0 / SCI_HDAT1: what the decoder is currently playing. Zero
        // while nothing is being decoded, which is exactly how players tell
        // "idle" from "playing" (see the note in NgsMp3.cpp).
        if (!NgsMp3::active()) return 0;
        return (addr == 9) ? NgsMp3::hdat1() : NgsMp3::hdat0();
    }
    if (addr == 4) {
        // SCI_DECODE_TIME: real seconds from the decoder; stub mode falls
        // back to the byte-count estimate (bytes * 8 / 128000).
        if (NgsMp3::active()) return NgsMp3::decodeTimeSec();
        return (uint16_t)(s_mp3_md_bytes >> 14);
    }
    return s_mp3_reg[addr & 0x0F];
}

// One byte clocked into the SCI control interface (MC_SEND, NCS active).
// Frames: write = 02 addr hi lo; read = 03 addr xx xx (responses appear in
// MC_READ during the two trailing bytes).
static void __not_in_flash_func(ngs_mp3_mc_send)(uint8_t v) {
    switch (s_mp3_sci_idx) {
        case 0:
            s_mp3_sci[0] = v;
            s_mp3_rx = 0xFF;
            s_mp3_sci_idx = 1;
            break;
        case 1:
            s_mp3_sci[1] = v & 0x0F;
            s_mp3_rx = 0xFF;
            s_mp3_sci_idx = 2;
            break;
        case 2:
            if (s_mp3_sci[0] == 0x03) {
                s_mp3_rx = (uint8_t)(ngs_mp3_read_reg(s_mp3_sci[1]) >> 8);
            } else {
                s_mp3_reg[s_mp3_sci[1]] = (uint16_t)((s_mp3_reg[s_mp3_sci[1]] & 0x00FF) | (v << 8));
                s_mp3_rx = 0xFF;
            }
            s_mp3_sci_idx = 3;
            break;
        case 3:
            if (s_mp3_sci[0] == 0x03) {
                s_mp3_rx = (uint8_t)(ngs_mp3_read_reg(s_mp3_sci[1]) & 0xFF);
            } else {
                s_mp3_reg[s_mp3_sci[1]] = (uint16_t)((s_mp3_reg[s_mp3_sci[1]] & 0xFF00) | v);
                if (s_mp3_sci[1] == 4) s_mp3_md_bytes = 0;  // DECODE_TIME write resets it
                // Completed register write → the decoder (MODE soft reset and
                // SM_DIFF, BASS tone stage, DECODE_TIME clear, VOL attenuation).
                NgsMp3::sciWrite(s_mp3_sci[1], s_mp3_reg[s_mp3_sci[1]]);
                s_mp3_rx = 0xFF;
            }
            s_mp3_sci_idx = 0;
            break;
    }
}

// SETNCLR write protocol (INTENA/INTREQ/SCTRL): D7=1 sets the bits selected
// in the written mask, D7=0 clears them; unselected bits are untouched.
static inline uint8_t ngs_setnclr(uint8_t reg, uint8_t value, uint8_t mask) {
    uint8_t bits = value & mask;
    return (value & 0x80) ? (uint8_t)(reg | bits) : (uint8_t)(reg & ~bits);
}

// Register file + clock + mapping to power-on state. Shared by the GSCTR
// warm reset (core1) and the full GS::reset() (core0, machine reset).
static void ngs_reset_regs() {
    s_ngs_cfg0    = NGS_CFG0_RESET;
    s_ngs_mpag    = 0;
    s_ngs_pg2_b0  = 0;      // RTL leaves mode_pg2 unreset (X until the first
                            // MPAG write); 0 keeps it consistent with mpag=0
    s_ngs_mpagex  = 0;
    s_ngs_intena  = 0x01;   // GS-compatible: timer INT running out of reset
    s_ngs_intreq  = 0;
    s_ngs_tim_frq = 0;
    s_ngs_int_div = 1;
    s_ngs_int_cnt = 0;
    s_ngs_sctrl   = 0x03;   // SDNCS=1, MCNCS=1
    s_ngs_dma_mod = 0;
    s_ngs_dma_cst = 0;
    ngs_zxdma_gate();       // window must not survive a warm reset (dma_zx.v rst_n)
    s_dac_mask    = 3;
    ngs_mp3_reset();
    NgsMp3::reset();
    ngs_apply_clock();
    ngs_rebuild_map();
}

// Warm reset (host GSCTR C_GRST, executed on core1 from step()): registers
// and CPU restart from ROM, RAM contents survive — like the real card's
// reset without FPGA reconfiguration.
static NGS_OVL_CODE __attribute__((noinline)) void ngs_warm_reset() {
    ngs_reset_regs();
    // The host handshake SURVIVES a C_GRST. top.v routes the $33 reset into
    // `internal_reset_n` — "internal reset for everything": ports (GSCFG0 back
    // to NOROM=0, so the flash LOADER runs), DMA, the Z80 — but zxbus.v gives
    // command_reg_out, the data registers, command_bit and data_bit NO reset
    // term (only its async-toggle sync chains take rst_n). So a command the
    // host writes right after its own OUT (#33),#80 stays pending with D0 up,
    // and what happens to it is the LOADER's business: RDBYT01 reads it if it
    // lands inside the loader's 256-poll window, RDBYT03 clears the bit
    // unconditionally after the LDIR, and the GS image's INIT clears it again
    // and writes 0 to the data port. Our FIFOs collapse to what the single
    // hardware registers would hold — the newest byte — and the flags stand.
    //
    // Wiping FIFOs + reg_status here lost the `#23` Wild Commander's GS Player
    // writes ~0.6 ms after its own reset whenever core1 consumed the latched
    // reset AFTER the write: D0 came back clear with nothing dispatched, the
    // player's wait loop fell through and it read a stale latch as the page
    // count (analysis 2026-09-21). The explicit flush belongs to F11
    // (GS::hostIfaceFlush, called before ngsReset), not to C_GRST.
    if (s_cmd_fifo_w  - s_cmd_fifo_r  > 1) s_cmd_fifo_r  = s_cmd_fifo_w  - 1;
    if (s_host_fifo_w - s_host_fifo_r > 1) s_host_fifo_r = s_host_fifo_w - 1;
    if (s_g2h_w       - s_g2h_r       > 1) s_g2h_r       = s_g2h_w       - 1;
    s_gs_booted    = false;
    g_gs_main_loop = false;
    // A reset cancels a pending NMI. This could not matter while z80_nmi() was
    // called the moment the request arrived; now that step() may DEFER it (the
    // core's reject latch would otherwise swallow it — see the NMI note there),
    // a request can outlive the reset and fire into the freshly restarted
    // loader, whose 0x0066 is blank flash (0xFF = RST 38).
    s_ngs_nmi_pending = false;
    NgsSd::warmReset();
    z80_instant_reset(&s_cpu);
}

static NGS_OVL_CODE __attribute__((noinline)) zuint8 ngs_cb_in(void* ctx, zuint16 port) {
    (void)ctx;
    uint8_t v;
    switch (port & 0xFF) {
        case 0x01:  // ZXCMD
            v = gsio_in_cmd();
            // NO boot gate here. Reading ZXCMD used to be taken as "the
            // dispatcher is up" and released hostWriteBB's wait — but the very
            // first thing the flash LOADER does is read this port, twice, for
            // its 0x55/0xAA magic handshake (fw ROM 0x0021 and 0x003B), long
            // before it has walked the SD card, fallen back to the flash GS
            // image and started that image's dispatcher. So the gate opened
            // microseconds into a warm reset and every command the guest sent
            // during the ~1-2 s boot was delivered into a half-initialised
            // firmware. That is exactly the failure this gate exists to
            // prevent, and it is what it looks like when it happens: the
            // GS-Z80 running a NOP sled (hw 2026-08-07, TheLink after its
            // OUT (#33),#80 warm reset — card at 0x41F9 in zeroed memory with
            // command 0x18 still unacknowledged, ZX spinning at 7864).
            // The honest signal is the SECOND OUT (03) ("fw dispatcher ready"),
            // handled in ngs_cb_out; a firmware that never gets there still
            // falls through hostWriteBB's 5 s cap.
            break;
        case 0x02:  // ZXDATRD
            v = gsio_in_data();
            break;
        case 0x03:
            v = gsio_in_selfdata();
            break;
        case 0x04: {  // ZXSTAT — card view: reply-bit RTL rule, see above
            v = ngs_card_status();
            const uint16_t pc = Z80_PC(s_cpu);
            if (pc == 0x0270 || pc == 0x0281) s_fw_idle_polls++;   // fw dispatcher idle loop
#if GS_PERF_TRACE
            s_perf_p04_total++;
            if (pc == s_perf_p04_pc) s_perf_p04_spin++;
            s_perf_p04_pc = pc;
#endif
            break;
        }
        case 0x05:  // CLRCBIT
            gsio_clr_cbit();
            v = 0xFF;
            gs_trace_gs(TR_IN05, 0, GS::reg_status);
            break;
        case 0x0A: v = ngs_card_status(); ngs_damnport1(); break;
        case 0x0B: v = ngs_card_status(); ngs_damnport2(); break;
        case 0x0C: v = s_ngs_intena;  break;
        case 0x0D: v = s_ngs_intreq;  break;
        case 0x0E: v = s_ngs_tim_frq; break;
        case 0x0F: v = s_ngs_cfg0;    break;  // "acts as memory cell"
        case 0x10: v = s_ngs_mpagex;  break;
        case 0x11: v = s_ngs_sctrl;   break;
        case 0x12:  // SSTAT: b0 MDDRQ (decoder input-ring headroom; stub mode
                    // reads 1 always — a 0-stub wedges NPL's init poll),
                    // b1 SDDET, b2 SDWP=0, b3 MCRDY=1 (control SPI always ready)
            v = 0x08 | (NgsMp3::mddrq() ? 0x01 : 0x00)
                     | (NgsSd::cardPresent() ? 0x02 : 0x00);
            break;
        case 0x13: v = NgsSd::lastRx(); break;  // SD_READ
        case 0x14: v = NgsSd::rstr();   break;  // SD_RSTR
        case 0x15: v = s_mp3_rx; break;         // MC_READ — VS1011 SCI model
        case 0x1B: v = s_ngs_dma_mod; break;
        // #1C-#1F belong to whichever module DMA_MOD selected; only module 1
        // (ZX) exists here. dma_zx.v reads back the LIVE address, which the
        // host's accesses have already incremented — the doc calls this out
        // ("адреса например инкрементируются иногда"), and it is how the card
        // learns how much the host actually transferred.
        case 0x1C: v = (s_ngs_dma_mod == 1) ? (uint8_t)((s_ngs_dma_pos >> 16) & 0x3F) : 0xFF; break;
        case 0x1D: v = (s_ngs_dma_mod == 1) ? (uint8_t)((s_ngs_dma_pos >> 8) & 0xFF)  : 0xFF; break;
        case 0x1E: v = (s_ngs_dma_mod == 1) ? (uint8_t)(s_ngs_dma_pos & 0xFF)         : 0xFF; break;
        case 0x1F: v = (s_ngs_dma_mod == 1) ? (uint8_t)(s_ngs_dma_cst | 0x7F)         : 0xFF; break;
        case 0x20: case 0x21: case 0x22: case 0x23:
            v = s_ngs_win[(port & 0xFF) - 0x20];
            break;
        default:
            v = 0xFF;
            break;
    }
    return v;
}

static NGS_OVL_CODE __attribute__((noinline)) void ngs_cb_out(void* ctx, zuint16 port, zuint8 value) {
    (void)ctx;
    switch (port & 0xFF) {
        case 0x00:  // MPAG
            s_ngs_mpag = value;
            // RTL: an MPAG write rebuilds mode_pg2 = {din[6:0], expag?din[7]:0};
            // its bit 0 is what #0A forces into the data bit (ngs_damnport1).
            s_ngs_pg2_b0 = (s_ngs_cfg0 & 0x08) ? (uint8_t)((value >> 7) & 1) : 0;
            GS::reg_page = value;  // keep pollPerf diagnostics meaningful
            ngs_rebuild_map();
            return;
        case 0x01:  // LEDCTR: D0=0 → LED on (board LED; state kept, not wired)
            s_ngs_led = value & 1;
            return;
        case 0x02:
            // NOT a data-bit event. Settled against the RTL (2026-08-09): every
            // ports.v revision (C..current) lists exactly three data-bit events
            // — port02_rd, port03_wr, port0a_wrrd — and port02_rd is
            // `a==ZXDATRD && port_rd`, reads only. A card-side WRITE to #02
            // does nothing on the hardware. The gsio_ack_data() that used to
            // sit here was classic-GS heritage (that path keeps it); fw 1.11
            // and NPL never execute OUT (02), so dropping it is also
            // behavior-neutral for known software.
            gs_trace_gs(TR_OUT02, value, GS::reg_status);
            return;
        case 0x03:  // ZXDATWR
            if (!g_gs_main_loop && !s_ngs_grst_pending) {
                // The fw's INIT writes port 03 twice before its dispatcher exists
                // (`XOR A / OUT (ZXDATWR)` and NUMPG) and nobody reads them: on
                // hardware INITVAR's closing `IN (ZXDATRD)` drops data_bit and
                // data_reg_in simply holds the last byte. Our card-side IN (02)
                // deliberately does not drop the g2h queue (ZP4 needs it), so
                // both bytes used to sit there with D7 up for the whole session
                // — and a host that writes #B3 and waits for D7 to CLEAR (TheLink's
                // 0x18/0x19 upload at 786A) waited for ever, because gsio_in_data
                // keeps D7 while g2h is non-empty (hw log 2026-09-21: fw idle at
                // 026E-0277, cmd=18/0, st=80, b3=0). So a boot-phase write is a
                // LATCH update: no queue entry, anything queued before the boot is
                // gone (unreadable on hardware too once INITVAR ran), D7 follows
                // what the HOST still has pending. GS Player's stale-latch detect
                // reads NUMPG here, deterministically.
                GS::reg_data_gs = value;
                s_g2h_r = s_g2h_w;
                s_card_reply_bit = 0;
                if (gs_hs_idle()) gs_d7_clear_recheck();
            } else {
                gsio_out_data(value);
            }
            // Boot progress, mirroring the GS-ROM lineage (fw 1.11 derives
            // from Stinger's GS 1.04): first OUT(03) = RAM test done, second
            // = init done, dispatcher ready. Without releasing the gate here,
            // hostWriteBB stalls 2 s on the very FIRST command a program
            // sends — short-timeout detects (NPL) then report "No GS".
            if (s_ngs_grst_pending) {
                // A host reset is latched and not yet consumed: this OUT is the
                // OLD firmware's, not the reboot's (hostWriteCtrl dropped the
                // boot gate on core0; step() takes the reset before its next chunk).
            } else if (!s_gs_booted) {
                s_gs_booted = true;
                Debug::log("NGS: first ZXDATWR %02X (fw alive)", (unsigned)value);
            } else if (!g_gs_main_loop) {
                g_gs_main_loop = true;
                // (A boot-boundary #B3 drain lived here too — same story as
                // the one in hostWriteBB: a symptom fix for the step()
                // deadlock. Reverted.)
                ngs_fw_ready();   // flash: log + (our reboot) forget the old activity
            }
            gs_trace_gs(TR_OUT03, value, GS::reg_status);
            return;
        case 0x05:
            gsio_clr_cbit();
            gs_trace_gs(TR_OUT05, 0, GS::reg_status);
            return;
        case 0x06: case 0x07: case 0x08: case 0x09:  // VOL1-4
            GS::reg_vol[(port & 0xFF) - 0x06] = value & 0x3F;
            return;
        case 0x16: case 0x17: case 0x18: case 0x19:  // VOL5-8
            GS::reg_vol[4 + ((port & 0xFF) - 0x16)] = value & 0x3F;
            return;
        case 0x0A: ngs_damnport1(); return;  // write has the same effect as read
        case 0x0B: ngs_damnport2(); return;
        case 0x0C:  // INTENA (SETNCLR, bits 0-2)
            s_ngs_intena = ngs_setnclr(s_ngs_intena, value, 0x07);
            return;
        case 0x0D:  // INTREQ (SETNCLR, bits 0-2) — clears pending requests
            s_ngs_intreq = ngs_setnclr(s_ngs_intreq, value, 0x07);
            return;
        case 0x0E: {  // TIM_FRQ: 37500 Hz / {1,2,4,8,16,64,256,1024}
            static const uint16_t div_tab[8] = {1, 2, 4, 8, 16, 64, 256, 1024};
            s_ngs_tim_frq = value & 0x07;
            s_ngs_int_div = div_tab[s_ngs_tim_frq];
            s_ngs_int_cnt = 0;
            return;
        }
        case 0x0F: {  // GSCFG0
            uint8_t prev = s_ngs_cfg0;
            s_ngs_cfg0 = value;
            s_dac_mask = (value & 0x04) ? 7 : 3;         // 8CHANS
            if ((prev ^ value) & 0x30) ngs_apply_clock();  // CKSEL
            if ((prev ^ value) & 0x0B) ngs_rebuild_map();  // NOROM/RAMRO/EXPAG
            return;
        }
        case 0x10:  // MPAGEX
            s_ngs_mpagex = value;
            ngs_rebuild_map();
            return;
        case 0x11: {  // SCTRL (SETNCLR, bits 0-5)
            uint8_t prev = s_ngs_sctrl;
            s_ngs_sctrl = ngs_setnclr(s_ngs_sctrl, value, 0x3F);
            if ((prev ^ s_ngs_sctrl) & 0x01) {
                NgsSd::csEdge(!(s_ngs_sctrl & 0x01));  // SDNCS is active-low
            }
            if ((prev ^ s_ngs_sctrl) & 0x02) {
                s_mp3_sci_idx = 0;                     // MCNCS edge resets SCI frame
            }
            if ((prev ^ s_ngs_sctrl) & 0x04) {
                // MPXRS is the decoder's hardware reset (active low).
                if (!(s_ngs_sctrl & 0x04)) { ngs_mp3_reset(); NgsMp3::reset(); }
            }
            return;
        }
        case 0x13:  // SD_SEND
            NgsSd::xfer(value);
            return;
        case 0x14:  // MD_SEND — MP3 data stream into the decoder
            s_mp3_md_bytes++;           // stub-mode DECODE_TIME fallback
            NgsMp3::mdSend(value);
            return;
        case 0x15:  // MC_SEND — MP3 control (VS1011 SCI model)
            if (!(s_ngs_sctrl & 0x02)) ngs_mp3_mc_send(value);  // MCNCS active-low
            return;
        case 0x1B:  // DMA_MOD — ports.v: 3 bits, 0 = none, 1 = ZX, 2 = SD, 3 = MP3
            s_ngs_dma_mod = value & 0x07;
            ngs_zxdma_gate();
            return;
        case 0x1C: case 0x1D: case 0x1E:  // DMA_HAD/MAD/LAD of the selected module
            if (s_ngs_dma_mod == 1) {
                uint32_t p = s_ngs_dma_pos;
                switch (port & 0xFF) {
                    case 0x1C: p = (p & 0x00FFFFu) | ((uint32_t)(value & 0x3F) << 16); break;
                    case 0x1D: p = (p & 0x3F00FFu) | ((uint32_t)value << 8);           break;
                    default:   p = (p & 0x3FFF00u) | value;                            break;
                }
                s_ngs_dma_pos = p;
            }
            return;
        case 0x1F:   // DMA_CST — b7 = window open, the rest undefined
            if (s_ngs_dma_mod == 1) {
                s_ngs_dma_cst = value & 0x80;
                ngs_zxdma_gate();
            } else if (value & 0x80) {
                // SD (2) and MP3 (3) DMA move data between card RAM and the
                // SPI/decoder blocks, which we already emulate byte-at-a-time
                // through their own ports — the fw only uses these on paths that
                // work without them, so keep the warn-once stub.
                static uint8_t warned = 0;
                if (!(warned & (1u << (s_ngs_dma_mod & 7)))) {
                    warned |= (uint8_t)(1u << (s_ngs_dma_mod & 7));
                    Debug::log("NGS: DMA module %u not emulated", (unsigned)s_ngs_dma_mod);
                }
            }
            return;
        case 0x20: case 0x21: case 0x22: case 0x23: {  // WIN0-3 — stub latches
            s_ngs_win[(port & 0xFF) - 0x20] = value;
            // Current-rev RTL: pg2_wr loads mode_pg2 unshifted, so a PG2 write
            // retargets the #0A data bit even with the paging itself stubbed.
            if ((port & 0xFF) == 0x22) s_ngs_pg2_b0 = value & 1;
            static bool win_warned = false;
            if (!win_warned) {
                win_warned = true;
                Debug::log("NGS: WIN0-3 paging not emulated (port %02X <- %02X)",
                           (unsigned)(port & 0xFF), (unsigned)value);
            }
            return;
        }
        default:
            return;
    }
}

// Called by redcode for all three INT modes (IM0/IM1/IM2) at the INTA
// M-cycle — the moment the Z80 acknowledges the interrupt. We deassert
// INT_LINE here instead of after a blind 32T window; this implements the
// level-triggered model: INT stays asserted until acknowledged, so
// firmware running DI for >32T no longer silently drops the interrupt.
static zuint8 __not_in_flash_func(gs_cb_inta)(void* ctx, zuint16 pc) {
    (void)ctx; (void)pc;
    s_int_pending = false;
    z80_int(&s_cpu, Z_FALSE);
    return 0xFF;  // IM0: RST 38h  |  IM2: vector at (I<<8)|0xFF = 0x17FF → ISR
}


// Hot path: fetch_opcode/fetch run on every Z80 instruction. GS firmware
// code lives entirely in 0x0000-0x7FFF (ROM + work_ram); banked PSRAM
// pages at 0x8000-0xFFFF hold sample data only and are never executed.
//
// We keep an 8-entry page table (one slot per 8 KB of address space, indexed
// by address >> 13). Each slot points to the base of a contiguous SRAM-/
// flash-resident buffer, so a fetch turns into a single load + offset add
// — no branches. Slot 0 (ROM page 0) is set at init; slot for the banked
// region (>=0x8000) is left null so the fallback handles it.
// (Forward-declaration of s_fetch_page is above gs_cb_read.)

static inline void gs_init_fetch_pages(void) {
    s_fetch_page[0] = ROM_GS_M + 0x0000;        // 0x0000-0x1FFF
    s_fetch_page[1] = ROM_GS_M + 0x2000;        // 0x2000-0x3FFF
    s_fetch_page[2] = s_gs_work_ram + 0x0000;   // 0x4000-0x5FFF
    s_fetch_page[3] = s_gs_work_ram + 0x2000;   // 0x6000-0x7FFF
    // Slots 4-7 stay null; firmware never executes from there.
    for (int i = 4; i < 8; i++) s_fetch_page[i] = nullptr;
}

static __attribute__((noinline)) zuint8 __not_in_flash_func(gs_cb_fetch_opcode)(void* ctx, zuint16 address) {
    (void)ctx;
    const uint8_t* base = s_fetch_page[address >> 13];
    GS_MP(base, address, 2);
    if (base) return base[address & 0x1FFF];
    // Defensive fallback if firmware ever jumps into banked PSRAM.
    return gs_mem_raw_read(address);
}
static __attribute__((noinline)) zuint8 __not_in_flash_func(gs_cb_fetch)(void* ctx, zuint16 address) {
    (void)ctx;
    const uint8_t* base = s_fetch_page[address >> 13];
    if (base) return base[address & 0x1FFF];
    return gs_mem_raw_read(address);
}
static zuint8 __not_in_flash_func(gs_cb_nop)(void* ctx, zuint16 address) {
    (void)ctx; (void)address;
    return 0;
}

// Direct-call entry points used by Z80_redcode.c when GS_Z80_DIRECT_CALLBACKS
// is defined. Each is a thin wrapper around the gs_cb_* function the static
// callback table would dispatch to anyway, but reached via a normal direct
// call so the M33 branch predictor doesn't get clobbered on every Z80
// instruction. Marked __not_in_flash_func so they live with the redcode in
// SRAM (.time_critical) and don't introduce a flash hop on the hot path.
extern "C" {
zuint8 __not_in_flash_func(gs_direct_fetch_opcode)(zuint16 address) { return gs_cb_fetch_opcode(nullptr, address); }
zuint8 __not_in_flash_func(gs_direct_fetch       )(zuint16 address) { return gs_cb_fetch       (nullptr, address); }
zuint8 __not_in_flash_func(gs_direct_read        )(zuint16 address) { return gs_cb_read        (nullptr, address); }
void   __not_in_flash_func(gs_direct_write       )(zuint16 address, zuint8 value) { gs_cb_write(nullptr, address, value); }
zuint8 __not_in_flash_func(gs_direct_in          )(zuint16 port)    { return gs_cb_in          (nullptr, port); }
void   __not_in_flash_func(gs_direct_out         )(zuint16 port, zuint8 value) { gs_cb_out     (nullptr, port, value); }
}

uint32_t GS::configuredRamBytes() {
    if (Config::gs_enabled == 2) {
        // NeoGS: total RAM 512K/2M/4M (fw 1.11 auto-detects exactly these).
        // The PSRAM reservation excludes the 64 KB low part (physical pages
        // 0+1), which is pointer-backed via s_workRamBuf.
        // On TS-Conf the card is CAPPED at 2 MB (owner, 2026-09-21): the machine's
        // own 4 MB page strip and the card's sample RAM share one 8 MB butter chip,
        // and 4 MB + 4 MB + the arena does not fit — the strip would run degraded
        // (Config::TSCONF_PAGES is fixed, nothing else can give). The persisted
        // pick is left alone: every consumer (Buffer::pageBudget, GS::init, the
        // Hardware Info line) derives from THIS function, so the cap is one place.
        uint32_t total = 2u << 20;
        if (Config::gs_ram_size == 0)      total = 512u << 10;
        else if (Config::gs_ram_size == 1) total = 2u << 20;   // no 1 MB on NGS
        else if (Config::gs_ram_size >= 3 && Config::arch != A_TSCONF) total = 4u << 20;
        return total - NGS_LOW_RAM_SIZE;
    }
    uint32_t bytes = 2u << 20;                       // default 2 MB
    if (Config::gs_ram_size == 0)      bytes = 512u << 10;
    else if (Config::gs_ram_size == 1) bytes = 1u  << 20;
    // Round up to power-of-2, min 128 KB, cap 2 MB (matches init()).
    uint32_t rounded = 0x20000;
    while (rounded < bytes && rounded < (2u << 20)) rounded <<= 1;
    return rounded;
}

uint32_t GS::clockHz() { return GS_CLOCK_HZ; }

void GS::setAhead(uint32_t ms) {
    if (ms == s_ahead_ms) return;
    s_ahead_ms  = ms;
    s_dt_cap_us = ms ? ms * 1000u : 1000u;
    uint32_t t = ms ? ms * GS_INT_HZ / 1000u : GS_RING_TARGET;
    if (t > s_ring_size / 2) t = s_ring_size / 2;
    s_ring_target = t;
    gs_derive_clock_consts();
#if !HOST_BUILD
    if (ms && enabled && !s_ngs_boot_hold) s_ahead_inject_t = ms * (GS_CLOCK_HZ / 1000u);
#endif
}

// The eLeMeNt pair draw withholds its row pumps while the beam is close (tear-free); at a
// picture change it draws every frame, the beam is always close, and the credit ran into
// the 24 ms cap: GS time dropped, the sound broke at every change (hw 2026-11-20, LIMSHOWM:
// GS 9-17 MHz, cred=480000, row pumps 20 given / 129 withheld). Past half the cap the
// sound wins over the tear.
bool GS::behind() {
    if (!s_ahead_ms) return false;
    const uint32_t gap = time_us_32() - s_pump_last_us;
    const int32_t owed = s_pump_credit_t + (int32_t)(((uint64_t)(gap < 30000u ? gap : 30000u) * s_t_per_us_q16) >> 16);
    return owed > s_credit_cap / 2;
}

void GS::setClock() {
    if (neogs) {
        // NeoGS follows GSCFG0 CKSEL unless Config::ngs_clock forces a rate;
        // either way ngs_apply_clock() owns the decision. (Called with the
        // current cfg0 — 10 MHz out of reset.)
        ngs_apply_clock();
        return;
    }
    uint8_t ci = Config::gs_clock < 5 ? Config::gs_clock : 1;
    GS_CLOCK_HZ   = GS_CLOCK_TABLE[ci];
    GS_INT_PERIOD = GS_CLOCK_HZ / GS_INT_HZ;
    gs_derive_clock_consts();
}

// Every failure exit of init() goes through this. `neogs` is set at the top (setClock
// and the allocation sizes below both branch on it), and leaving it set after a failed
// init made ESPectrum::loop pump NgsSd/NgsMp3 every frame and turned the frame-pacing
// waits into spin loops on a card that does not exist.
// Boot notice (OSDMain.cpp) — GS::init runs from setup(), long before video is up,
// so a Debug::log alone leaves the user with GS=On in the menu and no sound and no
// explanation ("Apply & reboot → nothing happens", m1p2 2026-08-13).
extern "C" void osd_boot_notice(const char* msg);

static bool gs_init_failed(const char* why = "not enough memory") {
    GS::neogs = s_ngs = false;
    char msg[64];
    snprintf(msg, sizeof(msg), "General Sound off: %s", why);
    osd_boot_notice(msg);
    return false;
}

bool GS::init(uint32_t ram_size_bytes) {
    if (enabled) return true;
    neogs = s_ngs = (Config::gs_enabled == 2);

    // NeoGS needs butter PSRAM, and the check has to be here rather than only in the
    // menu: a config carried over from another board (or written before this rule)
    // would otherwise take the whole heap and panic the NEXT allocator call.
    // Everything NeoGS holds is NEED_POINTER — 64 KB of physical pages 0+1 (the card
    // firmware executes from there under NOROM) + an 8 KB blank ROM page + 16 KB of
    // DAC rings + ~58 KB of MP3 decoder state — and SPI PSRAM cannot serve a pointer,
    // so on a butter-less board all ~149 KB come out of a 185 KB heap. VIDEO::Init
    // then asks for its ~77 KB framebuffer and pico_malloc PANICS rather than
    // returning NULL: the board reboot-loops on "Out of memory" with no way back to
    // the menu (m1p2, hw 2026-08-13). Fall back to Off, not to classic GS — silently
    // swapping in a different sound card would be worse than reporting none.
    if (s_ngs && butter_psram_size() == 0) {
        Debug::log("GS::init: NeoGS needs butter PSRAM (72 KB of card RAM must be "
                   "pointer-backed; SPI PSRAM cannot) — General Sound off");
        Config::gs_enabled = 0;
        return gs_init_failed("NeoGS needs internal PSRAM");
    }
    // The NeoGS firmware image (NGS_ROM.c) lives in the tradeable .psramroms. Only a
    // butter-less board trades it, but one whose module was swapped for a butter one
    // after the trade has butter AND a spent range — refuse rather than run a GM.DLS
    // bank as Z80 code.
    if (s_ngs && !FlashRoms::romsUsable()) {
        Debug::log("GS::init: NeoGS ROM missing in flash - General Sound off");
        Config::gs_enabled = 0;
        return gs_init_failed("NeoGS ROM missing in flash");
    }
    setClock();

    if (!s_ngs) {
        uint32_t rounded = 0x20000;
        while (rounded < ram_size_bytes && rounded < (2u << 20)) rounded <<= 1;
        ram_size_bytes = rounded;
    }
    // NeoGS: ram_size_bytes is the PSRAM reservation from configuredRamBytes()
    // (total − 64 KB pointer-backed low part) — not a power of two, no rounding.

    uint32_t psram = butter_psram_size();
    if (psram > 0) {
        // Butter XIP path — fast, direct SRAM pointer at 0x11000000.
        size_t butter_used  = (size_t)butter_pages * MEM_PG_SZ;
        size_t divmmc_total = DivMMC::use_psram
            ? (size_t)DIVMMC_BUTTER_BYTES
            : 0;
        size_t reserved_below = butter_used + divmmc_total;

        if ((size_t)psram < reserved_below + ram_size_bytes) {
            Debug::log("GS::init: not enough butter PSRAM (need %u, have %u free)",
                       (unsigned)ram_size_bytes, (unsigned)(psram - reserved_below));
            return gs_init_failed("not enough PSRAM for sample RAM");
        }

        s_gs_use_spi  = false;
        s_gs_ram      = PSRAM_DATA + (psram - ram_size_bytes);
        s_gs_ram_base = 0;
    } else {
        // SPI PSRAM fallback — MURM v1.4 (RP2350 on PCB with plain SPI PSRAM).
        // ~30× slower than XIP. MemESP places swap pages bottom-up at offset
        // i*16KB, so we reserve the top of PSRAM and place GS RAM there.
        // Memory map: [0 .. gs_base) = MemESP swap pool,
        //             [gs_base .. spi_size) = GS RAM.
        uint32_t spi = psram_size();
        if (spi == 0) {
            Debug::log("GS::init: no PSRAM (butter or SPI)");
            return gs_init_failed("no PSRAM for sample RAM");
        }
        // Make sure the MemESP swap pool fits below GS RAM. Its top is the page
        // budget, not MEM_PG_CNT: a Murmuzavr page count larger than the chip is
        // capped by Buffer::pageBudgetSpi(), which already holds this region back.
        size_t memesp_max = Buffer::spiPageExtent();
        if ((size_t)spi < memesp_max + ram_size_bytes) {
            Debug::log("GS::init: SPI PSRAM too small (%u, need %u + %u memesp)",
                       (unsigned)spi, (unsigned)ram_size_bytes, (unsigned)memesp_max);
            return gs_init_failed("PSRAM too small for sample RAM");
        }
        s_gs_use_spi  = true;
        s_gs_ram      = nullptr;
        s_gs_ram_base = spi - ram_size_bytes;
        Debug::log("GS::init: SPI PSRAM @ +%u MB (slow path, expect MOD glitches)",
                   (unsigned)(s_gs_ram_base >> 20));
    }
    s_gs_ram_mask = ram_size_bytes - 1;   // GS only; NGS bank offsets are pre-masked
    gs_ram_size   = ram_size_bytes;
    s_ngs_ram_total = s_ngs ? ram_size_bytes + NGS_LOW_RAM_SIZE : 0;

    // Work RAM + DAC rings → butter PSRAM (else heap). Allocated via Buffer, so this
    // MUST run after Buffer::initPools() (see ESPectrum::setup ordering).
    // NeoGS needs the whole 64 KB of physical pages 0+1 pointer-backed (firmware
    // executes from page 0 under NOROM) plus one 8 KB blank page (0xFF) that
    // serves unpopulated ROM chunks.
    // Classic GS on butter allocates nothing here: the work RAM is the page-1
    // bank-3 slice of s_gs_ram itself (GS_WORK_RAM_OFF), which is what makes the
    // two windows one memory. Classic GS on SPI PSRAM keeps a dedicated buffer
    // (NEED_POINTER never picks SPI, so it lands in SRAM — the firmware's stack
    // cannot live behind an SPI transaction) and gs_p1b3 redirects to it.
    if (!s_gs_work_ram) {
        if (!s_ngs && !s_gs_use_spi) {
            s_gs_work_ram = s_gs_ram + GS_WORK_RAM_OFF;
        } else {
            size_t wsz = s_ngs ? (NGS_LOW_RAM_SIZE + 0x2000) : GS_WORK_RAM_SIZE;
            // Butter, not SRAM: a 72 KB SRAM placement for NeoGS was tried (2026-10-13)
            // and bought nothing measurable — TheLink's dragon 14.9 ms/frame with the low
            // RAM in butter vs 15.2 in SRAM — while costing 72 KB of heap.
            if (!s_workRamBuf.alloc(wsz, Buffer::NEED_POINTER | Buffer::PREFER_PSRAM)) return gs_init_failed();
            if (s_ngs) {
                s_ngs_low_ram = s_workRamBuf.data();
                s_ngs_blank   = s_ngs_low_ram + NGS_LOW_RAM_SIZE;
                s_gs_work_ram = s_ngs_low_ram + 0xC000;  // fixed 0x4000-0x7FFF region
            } else {
                s_gs_work_ram = s_workRamBuf.data();
            }
        }
    }
    // Ring depth: full on butter (the rings sit in XIP and cost no SRAM), half on a
    // butter-less board where both come out of the heap — see GS_RING_SIZE_MAX. Fixed
    // before the first alloc and never changed while the rings exist: the mask is read
    // by the consumer IRQ.
    if (!s_ring_L && !s_ring_R) {
        s_ring_size = butter_psram_size() ? GS_RING_SIZE_MAX : (GS_RING_SIZE_MAX / 2);
        s_ring_mask = s_ring_size - 1;
    }
    if (!s_ring_L) {
        if (!s_ringLBuf.alloc(GS_RING_SIZE * sizeof(int16_t), Buffer::NEED_POINTER | Buffer::PREFER_PSRAM)) return gs_init_failed();
        s_ring_L = (int16_t*)s_ringLBuf.data();
    }
    if (!s_ring_R) {
        if (!s_ringRBuf.alloc(GS_RING_SIZE * sizeof(int16_t), Buffer::NEED_POINTER | Buffer::PREFER_PSRAM)) return gs_init_failed();
        s_ring_R = (int16_t*)s_ringRBuf.data();
    }
    Debug::log("GS::init: work/rings on %s/%s/%s",
               s_workRamBuf.ok() ? s_workRamBuf.tierName() : "gsram-alias",
               s_ringLBuf.tierName(), s_ringRBuf.tierName());
    // PC prefetch cache stays in SRAM/heap — it hides PSRAM latency, don't move it.
    // NOT allocated for NeoGS on butter PSRAM (2026-09-22): ngs_map_half16 gives
    // every 8 KB window a pointer there (ROM chunk / blank / low RAM / s_gs_ram),
    // so gs_mem_raw_read and gs_cb_read never fall through to gs_pc_read — the
    // hw 2026-08-06 measurement ("private-cache calls -> 0") is that fact. The
    // 4.4 KB of heap it cost were pure waste on the one configuration that is
    // at the heap edge (576p + TS-Conf + NeoGS). Classic GS keeps it: its
    // gs_map_addr path still reads banked pages through the cache on butter
    // too. SPI PSRAM (MURM1) keeps it for both. gs_pc_invalidate_line and
    // GS::reset are no-ops without it; gs_pc_read reads butter directly.
    const bool want_pc = !(s_ngs && !s_gs_use_spi);
    if (want_pc) {
        if (!s_pc_data)     s_pc_data     = new uint8_t[GS_PC_SETS][GS_PC_WAYS][GS_PC_LINE_SZ];
        if (!s_pc_tag)      s_pc_tag      = new uint32_t[GS_PC_SETS][GS_PC_WAYS];
        if (!s_pc_next)     s_pc_next     = new uint8_t[GS_PC_SETS];
    } else {
        Debug::log("GS::init: prefetch cache skipped (NeoGS on butter: every window pointer-backed)");
    }

    if (s_ngs) {
        memset(s_ngs_low_ram, 0, NGS_LOW_RAM_SIZE);
        memset(s_ngs_low_ram + NGS_LOW_RAM_SIZE, 0xFF, 0x2000);  // blank ROM page
        // Fetch/write tables are built by ngs_reset_regs() from reset() below.
        // The MP3 decoder is NOT allocated here: NgsMp3 claims its ~24 KB of SRAM
        // and ~33 KB of PSRAM on the first MD_SEND byte instead, so a session that
        // never plays MP3 (which is nearly all of them) leaves that memory to the
        // framebuffer. See the lazy-allocation note in NgsMp3.cpp — a failure there
        // still just leaves the MP3 path in stub mode.
        s_ngs_boot_hold = true;   // parked until ngsBootRelease() (see pump)
#if NGS_SRAM_PAGES > 0
        // NeoGS SRAM page cache (see ngs_ram_ptr): butter-backed cards only, and only
        // while the heap keeps NGS_SH_RESERVE free after every 16 KB copy. Never on
        // the Spectrum Next: its video state (~19.5 KB) and hot-page frames are
        // claimed AFTER this, and a 16 KB copy left the session with 4 KB of heap
        // (hw 2026-11-04, 576p + NeoGS). Nor from the heap on the eLeMeNt ZX: its HGFX buffer
        // (48 KB + 16 KB reserve, ElmHgfx sramPromote) is claimed lazily later, and with the
        // cache in its place HGFXAGON fell back to the all-PSRAM speed (2026-11-05).
        // The eLeMeNt gets its pages LENT from the HGFX arena instead (GS::shLend, below):
        // 57 KB of SRAM nothing uses while a program stays out of the 8 bpp modes.
        // 64 -> 56 KB (2026-11-20): the GS-Z80 switch loop grew .gsovl by 8 KB, and a
        // Pentagon 1024 + NeoGS boot fell 104 B short of one page (hw: TheLink's dragon
        // without the cache, core0 IDL -2 400 against -1 400 with it).
        #define NGS_SH_RESERVE (56u * 1024u)
        const bool shNext = Config::arch == A_NEXT || Config::isElm();   // final here: setup's requestMachine ran
        memset(s_sh_page, 0, sizeof s_sh_page);
        memset(s_hot_pg, 0, sizeof s_hot_pg);
        memset(s_hot_hits, 0, sizeof s_hot_hits);
        s_sh_samples = 0;
        int nsh = 0;
        s_sh_lent = 0; s_lend_have = 0; s_lend_cmd = 0;
        for (int k = 0; k < NGS_SH_N; k++) {
            s_sh_buf[k] = nullptr;
            if (s_gs_use_spi || shNext || k >= NGS_SH_HEAP_MAX || getFreeHeap() < NGS_SH_PAGE + NGS_SH_RESERVE) continue;
            s_sh_buf[k] = (uint8_t*)tryMalloc(NGS_SH_PAGE);
            if (s_sh_buf[k]) nsh++;
        }
        // Compact: ngs_ram_ptr / the INT sampler test s_sh_buf[0] first.
        if (!s_sh_buf[0] && NGS_SH_N > 1 && s_sh_buf[NGS_SH_N - 1]) {
            s_sh_buf[0] = s_sh_buf[NGS_SH_N - 1]; s_sh_buf[NGS_SH_N - 1] = nullptr;
        }
        Debug::log("GS::init: NeoGS SRAM page cache %d x 16 KB, freeHeap=%u",
                   nsh, (unsigned)getFreeHeap());
#endif
    } else {
        memset(s_gs_work_ram, 0, GS_WORK_RAM_SIZE);
        gs_init_fetch_pages();   // hot-path fetch table: see gs_cb_fetch_opcode
    }
    if (s_pc_tag) {
        for (int i = 0; i < GS_PC_SETS; i++) {
            for (int w = 0; w < GS_PC_WAYS; w++) s_pc_tag[i][w] = ~0u;
            s_pc_next[i] = 0;
        }
    }

    memset(&s_cpu, 0, sizeof(s_cpu));
    s_cpu.context      = nullptr;
    s_cpu.fetch_opcode = gs_cb_fetch_opcode;
    s_cpu.fetch        = gs_cb_fetch;
    s_cpu.read         = gs_cb_read;
    s_cpu.write        = gs_cb_write;
    s_cpu.in           = gs_cb_in;
    s_cpu.out          = gs_cb_out;
    s_cpu.halt         = nullptr;
    s_cpu.nop          = gs_cb_nop;
    s_cpu.nmia         = nullptr;
    s_cpu.inta         = gs_cb_inta;
    s_cpu.int_fetch    = nullptr;
    s_cpu.ld_i_a       = nullptr;
    s_cpu.ld_r_a       = nullptr;
    s_cpu.reti         = nullptr;
    s_cpu.retn         = nullptr;
    s_cpu.hook         = nullptr;
    s_cpu.illegal      = nullptr;

    z80_power(&s_cpu, Z_TRUE);
    z80_instant_reset(&s_cpu);

    reset();
    enabled = true;
    Debug::log("GS::init: OK, ram=%u KB, backend=%s",
               (unsigned)(ram_size_bytes >> 10),
               s_gs_use_spi ? "SPI" : "XIP");
    return true;
}

void GS::deinit() {
    gs_begin_reset();
    enabled = false;
    g_ngs_zxdma = 0;    // never leave the host memory hook pointing at freed RAM
    s_gs_ram = nullptr;
    s_gs_ram_base = 0;
    s_gs_use_spi = false;
    s_gs_ram_mask = 0;
    gs_ram_size = 0;
    s_workRamBuf.free();    s_gs_work_ram = nullptr;   // free() is a no-op for the butter alias (never allocated)
#if NGS_SRAM_PAGES > 0
    for (int k = 0; k < NGS_SH_N; k++) { if (!(s_sh_lent & (1u << k))) free(s_sh_buf[k]); s_sh_buf[k] = nullptr; s_sh_page[k] = 0; }
    s_sh_lent = 0; s_lend_have = 0; s_lend_cmd = 0;   // lent arena pages: the lender's again
#endif
    s_ngs_low_ram = nullptr;
    s_ngs_blank   = nullptr;
    s_ngs_ram_total = 0;
    s_ringLBuf.free();      s_ring_L      = nullptr;
    s_ringRBuf.free();      s_ring_R      = nullptr;
    NgsMp3::deinit();
    delete[] s_pc_data;     s_pc_data     = nullptr;
    delete[] s_pc_tag;      s_pc_tag      = nullptr;
    delete[] s_pc_next;     s_pc_next     = nullptr;
    gs_end_reset();
}

static void gs_reset_state();

void GS::reset() {
#ifdef GS_DEBUG_TRACE
    // If we have trace data from before this reset and never dumped it (the
    // host reboot path that calls us from ESPectrum.cpp gets here BEFORE
    // pollPerf can fire its 3-second sticky-reset trigger), flush it now so
    // the post-mortem isn't lost. Skip if traceDump() already ran.
    if (s_trace_pos > 0 && !s_trace_dumped_on_reset) {
        Debug::log("GS::reset: trace flush before reset");
        traceDump();
    }
#endif
    gs_begin_reset();
    gs_reset_state();
    gs_end_reset();
}

// Everything GS::reset() does under the run lock — shared with the .pss load,
// which holds the lock for the whole load.
static void gs_reset_state() {
    using GS_ = GS;
    g_ngs_zxdma = 0;    // close the host memory window before anything else moves
    GS_::reg_command = 0;
    GS_::reg_data_zx = 0;
    GS_::reg_data_gs = 0;
    GS_::reg_status  = 0;
    GS_::reg_page    = 0;
    for (int i = 0; i < 8; i++) { GS_::reg_vol[i] = 0; GS_::reg_ch[i] = 0x80; }
    if (s_ngs && s_ngs_low_ram) {
        ngs_reset_regs();
        NgsSd::reset();   // core0-only (disk probe) — reset() runs on core0
    }
    GS_::int_count = 0;
    s_int_timer_ts = 0;
    s_int_pending = false;
    s_pump_last_us = 0;
    s_pump_credit_t = 0;
    s_pump_frac_t = 0;
    s_ahead_inject_t = 0;
    s_ring_wpos = 0;
    s_ring_rpos = 0;
    s_drain_frac = 0;
    s_drain_rate = GS_INT_HZ;
    s_depth_acc  = 0;
    s_depth_cnt  = 0;
    for (uint32_t i = 0; i < GS_RING_SIZE; i++) { s_ring_L[i] = 0; s_ring_R[i] = 0; }
    if (s_pc_tag) {
        for (int i = 0; i < GS_PC_SETS; i++) {
            for (int w = 0; w < GS_PC_WAYS; w++) s_pc_tag[i][w] = ~0u;
            s_pc_next[i] = 0;
        }
    }
    s_pc_last_line = ~0u;
    s_pc_last_buf  = nullptr;
    s_host_fifo_w = 0;
    s_host_fifo_r = 0;
    s_cmd_fifo_w = 0;
    s_cmd_fifo_r = 0;
    s_gs_booted    = false;
    g_gs_main_loop = false;
#ifdef GS_DEBUG_TRACE
    s_trace_pos    = 0;
    s_trace_dump_pending = false;
    s_trace_dumped_on_reset = false;
    for (int i = 0; i < 16; i++) s_trace_last_idx[i] = 0;
#endif
    if (GS_::enabled) {
        z80_instant_reset(&s_cpu);
        gs_trace_gs(TR_RESET, 0, GS_::reg_status);
    }
}

void __not_in_flash_func(GS::topUpBudget)(int tstates) {
    (void)tstates;
    // Budget mechanism removed: step() runs freely. GS-Z80 time is bounded
    // by how often the emulator gets called; we don't need an explicit cap.
}

#ifndef GS_BB_PROBE
#define GS_BB_PROBE 0
#endif
#if GS_BB_PROBE
// [BBT] cost probe (2026-12-03, TheLink dragon): wall time spent inside hostReadBB,
// and the part of it that is the pacing wait. core0 only; logged by pollPerf.
static uint32_t s_bbt_calls = 0, s_bbt_us = 0, s_bbt_pace_us = 0, s_bbt_t0 = 0;
#endif
void GS::pollPerf() {
#if GS_BB_PROBE
    {
        const uint32_t now = time_us_32();
        if (!s_bbt_t0) s_bbt_t0 = now;
        else if (now - s_bbt_t0 >= 1000000u) {
            const uint32_t dt = now - s_bbt_t0;
            if (s_bbt_calls)
                Debug::log("[BBT] %lu reads/s, in hostReadBB %lu us/s (pace %lu us/s) = %lu ns/read, %lu us/frame",
                           (unsigned long)s_bbt_calls, (unsigned long)s_bbt_us, (unsigned long)s_bbt_pace_us,
                           (unsigned long)((uint64_t)(s_bbt_us - s_bbt_pace_us) * 1000u / s_bbt_calls),
                           (unsigned long)((uint64_t)s_bbt_us * 20480u / dt));
            s_bbt_calls = s_bbt_us = s_bbt_pace_us = 0;
            s_bbt_t0 = now;
        }
    }
#endif
    if (s_forget_at_us && (int32_t)(time_us_32() - s_forget_at_us) >= 0) {
        s_forget_at_us = 0;
        s_host_last_us = s_out_change_us = time_us_32() - 2u * GS_IDLE_US;
        if (Config::arch == A_TSCONF) VIDEO::tsC1GsForget();
        Debug::log("NGS: launch: old card activity dropped");
    }
    // Idle-throttle transitions, logged from core0 (pump() lives on core1).
    {
        static bool s_idle_logged = false;
        const bool t = s_idle_throttled;
        if (t != s_idle_logged) {
            s_idle_logged = t;
            Debug::log("GS: idle throttle %s (episode %lu)", t ? "ON — card unobserved, GS-Z80 at 1/8 wall clock" : "off",
                       (unsigned long)s_idle_entries);
        }
    }
#if NGS_TRACE
    // NeoGS 1 Hz health line: where the GS-Z80 is executing (fw ROM idle
    // ~0x0xxx vs uploaded code high), mapping state, host handshake status
    // and SD traffic. Racy cross-core reads — diagnostics only. The UART
    // write blocks core0 ~2-4 ms (audible/visible once-per-second stutter),
    // hence the CMake toggle.
    if (s_ngs && enabled) {
        static uint32_t s_ngs_last_log = 0;
        uint32_t now = time_us_32();
        if (now - s_ngs_last_log >= 1000000) {
            s_ngs_last_log = now;
            NgsSd::Stats st;
            NgsSd::getStats(st);
            NgsMp3::Stats mp;
            NgsMp3::getStats(mp);
            // zxpc/ret + the pending command are here, not only in the `MP3:`
            // line, because that line is gated on #BB traffic — and the hang
            // this exists for is the one where the card waits for a command the
            // host never sends, so #BB traffic is exactly ZERO and the gated
            // sampler stays silent (hw 2026-08-07, TheLink: card parked in
            // `IN A,(01)/CP E/JR NZ` at 59A7 with st=01 and nothing at all
            // known about the ZX). cmd = last byte the host wrote to #BB and
            // how many are still queued; b3 = unread host→card data bytes.
            Debug::log("NGS: pc=%04X cfg0=%02X mpag=%02X st=%02X rs=%u pe=%lu px=%lu | zxpc=%04X ret=%04X cmd=%02X/%u b3=%u | ZDMA %u@%06lX rd=%lu wr=%lu | SD x=%lu rd=%lu wr=%lu err=%lu(r%lu/m%lu/s%lu bad=%08lX) sec=%lu cs=%d | MP3 fr=%lu junk=%lu ovr=%lu und=%lu hz=%lu",
                       (unsigned)Z80_PC(s_cpu), (unsigned)s_ngs_cfg0,
                       (unsigned)s_ngs_mpag, (unsigned)reg_status,
                       (unsigned)s_run_state,
                       (unsigned long)gs_dbg_pump_entries,
                       (unsigned long)gs_dbg_pump_exits,
                       (unsigned)gs_host_z80_pc(), (unsigned)gs_host_z80_ret(),
                       (unsigned)reg_command,
                       (unsigned)(s_cmd_fifo_w - s_cmd_fifo_r),
                       (unsigned)(s_host_fifo_w - s_host_fifo_r),
                       (unsigned)g_ngs_zxdma, (unsigned long)s_ngs_dma_pos,
                       (unsigned long)s_ngs_dma_rd, (unsigned long)s_ngs_dma_wr,
                       (unsigned long)st.xfers, (unsigned long)st.reads,
                       (unsigned long)st.writes, (unsigned long)st.errors,
                       (unsigned long)st.range_fail, (unsigned long)st.multi_fail,
                       (unsigned long)st.single_fail, (unsigned long)st.first_bad,
                       (unsigned long)st.last_sector, (int)st.cs_active,
                       (unsigned long)mp.frames, (unsigned long)mp.junk,
                       (unsigned long)mp.overruns, (unsigned long)mp.underruns,
                       (unsigned long)mp.hz);
        }
    }
#endif  // NGS_TRACE
#ifdef GS_DEBUG_TRACE
    if (s_trace_dump_pending) {
        s_trace_dump_pending = false;
        traceDump();
    }
    // Auto-triggers (only after GS finished init; one-shot per session):
    //
    // 1. Sticky reset/halt: host PC stays <0x100 for 3 consecutive samples
    //    (~3s with this 1Hz poll). One sample isn't enough — IM1 ISR vector
    //    is at 0x0038 and ZP4 spends much of its time in interrupt handlers,
    //    so a single hit is a false positive.
    //
    // 2. No-GS-activity stall: trace ring hasn't grown in 5+ samples. ZP4
    //    is alive (or at least not crashed to ROM) but GS comms have stopped
    //    — typically means a deadlock between host and GS, or ZP4 entered
    //    a passive state waiting for something that never happens.
    if (enabled && g_gs_main_loop && !s_trace_dumped_on_reset) {
        static uint8_t  s_low_pc_count = 0;
        static uint32_t s_last_trace_pos = 0;
        static uint8_t  s_no_activity_count = 0;
        uint16_t pc = gs_host_z80_pc();
        if (pc < 0x0100) {
            if (s_low_pc_count < 255) s_low_pc_count++;
        } else {
            s_low_pc_count = 0;
        }
        uint32_t pos = s_trace_pos;
        if (pos == s_last_trace_pos) {
            if (s_no_activity_count < 255) s_no_activity_count++;
        } else {
            s_no_activity_count = 0;
            s_last_trace_pos = pos;
        }
        if (s_low_pc_count >= 3 || s_no_activity_count >= 5) {
            s_trace_dumped_on_reset = true;
            const char* why = (s_low_pc_count >= 3)
                ? "host reset (PC<0x100 for 3s)"
                : "no GS activity for 5s";
            Debug::log("GS: %s, ZX_PC=%04X. Dumping state.", why, (unsigned)pc);
            // Snapshot GS-Z80 state — sometimes the GS is the one stuck.
            Debug::log("GS Z80: PC=%04X SP=%04X AF=%04X BC=%04X DE=%04X HL=%04X "
                       "IX=%04X IY=%04X page=%02X st=%02X",
                       (unsigned)Z80_PC(s_cpu), (unsigned)Z80_SP(s_cpu),
                       (unsigned)Z80_AF(s_cpu), (unsigned)Z80_BC(s_cpu),
                       (unsigned)Z80_DE(s_cpu), (unsigned)Z80_HL(s_cpu),
                       (unsigned)Z80_IX(s_cpu), (unsigned)Z80_IY(s_cpu),
                       (unsigned)reg_page, (unsigned)reg_status);
            traceDump();
            // Dump GS work_ram too — that's where ZP4 loads its CMD 0x13
            // jump-target handler. Knowing the actual loaded code lets us
            // diagnose whether the handler returned/halted correctly.
            dumpWorkRam(0x4000, 0x4000);
        }
    }
#endif  // GS_DEBUG_TRACE
#if GS_PERF_TRACE
    static uint32_t s_last_us = 0;
    uint32_t now = time_us_32();
    if ((now - s_last_us) < 1000000) return;
    uint32_t dt = now - s_last_us;
    s_last_us = now;
    if (!enabled) {
        gs_perf_idle_min        = 0x7FFFFFFF;
        gs_perf_idle_neg_frames = 0;
        gs_perf_frames          = 0;
        return;
    }

    // Snapshot + reset core1 counters
    uint32_t pc_calls = s_perf_pump_calls;
    uint32_t pc_idle  = s_perf_idle_calls;
    uint32_t pc_skip  = s_perf_pump_skip;
    uint32_t tst      = s_perf_tstates;
    uint32_t p04t     = s_perf_p04_total;
    uint32_t p04s     = s_perf_p04_spin;
    uint32_t dtmax    = s_perf_dt_max;
    uint32_t clamps   = s_perf_dt_clamps;
    int32_t  credmax  = s_perf_credit_max;
    s_perf_pump_calls = 0;
    s_perf_idle_calls = 0;
    s_perf_pump_skip  = 0;
    s_perf_tstates    = 0;
    s_perf_p04_total  = 0;
    s_perf_p04_spin   = 0;
    s_perf_dt_max     = 0;
    s_perf_dt_clamps  = 0;
    s_perf_credit_max = 0;

    // Host counters
    uint32_t b3w  = s_perf_h_b3w;
    uint32_t b3r  = s_perf_h_b3r;
    uint32_t bbw  = s_perf_h_bbw;
    uint32_t bbr  = s_perf_h_bbr;
    uint32_t hsw  = s_perf_h_spin_us;
    s_perf_h_b3w = 0;
    s_perf_h_b3r = 0;
    s_perf_h_bbw = 0;
    s_perf_h_bbr = 0;
    s_perf_h_spin_us = 0;

    // Core0 IDL stats
    int32_t  idle_min = gs_perf_idle_min;
    uint32_t neg      = gs_perf_idle_neg_frames;
    uint32_t fr       = gs_perf_frames;
    gs_perf_idle_min        = 0x7FFFFFFF;
    gs_perf_idle_neg_frames = 0;
    gs_perf_frames          = 0;

    uint32_t pc_h = s_perf_pc_hit;
    uint32_t pc_m = s_perf_pc_miss;
    s_perf_pc_hit = 0;
    s_perf_pc_miss = 0;

    // Audio path
    uint32_t ints     = s_perf_ints;
    uint32_t rfull    = s_perf_ring_full;
    uint32_t rund     = s_perf_ring_und;
    uint32_t rpart    = s_perf_ring_part;
    uint32_t rmin     = s_perf_ring_min;
    uint32_t rmax     = s_perf_ring_max;
    uint32_t clip     = s_perf_clip;
    s_perf_ints      = 0;
    s_perf_ring_full = 0;
    s_perf_ring_und  = 0;
    s_perf_ring_part = 0;
    s_perf_ring_min  = 0xFFFFFFFFu;
    s_perf_ring_max  = 0;
    s_perf_clip      = 0;
    if (rmin == 0xFFFFFFFFu) rmin = 0;   // consumer never ran this second

    // GS-Z80 effective MHz (12 MHz target)
    uint32_t gs_khz = (uint32_t)((uint64_t)tst * 1000u / dt);  // = T-states/ms
    // DAC sample rate actually produced (nominal GS_INT_HZ = 37500).
    uint32_t int_hz = (uint32_t)((uint64_t)ints * 1000000u / dt);

    // Skip first probe-only burst — only log if there's work or interesting stalls
    if (tst == 0 && b3w == 0 && b3r == 0 && fr == 0) return;

    // PSRAM cache miss rate as a percentage (0-100). Useful to spot bus
    // contention vs internal emulator work.
    uint32_t pc_miss_pct = (pc_h + pc_m) ? (pc_m * 100u / (pc_h + pc_m)) : 0;

    // Debug::log on core0 over UART is a blocking operation (~1.5-2 ms for
    // 200+ char line at 115200 baud): it self-induces a once-per-second IDL
    // stall of ~-2000 µs that shows up in its own numbers. Acceptable — this
    // whole function only exists in GS_PERF_TRACE=1 diagnostic builds.
    {
        uint32_t fifo_used = s_host_fifo_w - s_host_fifo_r;
        // Config self-id (sys/GS MHz) + pump-jitter triple: dtmax = longest gap
        // between pump() calls, clamp = gaps >1 ms (that GS time is DROPPED),
        // cred = deepest T-state backlog. The jitter is the distortion suspect:
        // average GS MHz can sit on target while the DAC updates arrive in bursts.
        Debug::log("PERF[%u/%uMHz]: fr=%u IDL_min=%d neg=%u | GS:%u.%uMhz dtmax=%u clamp=%u cred=%d pump=%u/%u p04=%u(spin=%u) pc_miss=%u/%u(%u%%) fifo=%u idle=%u%% | host: B3=%uw/%ur BB=%uw/%ur spin=%uus",
               (unsigned)(clock_get_hz(clk_sys) / 1000000u),
               (unsigned)(GS_CLOCK_HZ / 1000000u),
               (unsigned)fr,
               (int)idle_min,
               (unsigned)neg,
               (unsigned)(gs_khz / 1000), (unsigned)((gs_khz % 1000) / 100),
               (unsigned)dtmax,
               (unsigned)clamps,
               (int)credmax,
               (unsigned)(pc_calls - pc_skip),
               (unsigned)pc_calls,
               (unsigned)p04t,
               (unsigned)p04s,
               (unsigned)pc_m,
               (unsigned)(pc_h + pc_m),
               (unsigned)pc_miss_pct,
               (unsigned)fifo_used,
               (unsigned)(pc_calls ? pc_idle * 100u / pc_calls : 0u),
               (unsigned)b3w,
               (unsigned)b3r,
               (unsigned)bbw,
               (unsigned)bbr,
               (unsigned)hsw);
        // Second line: the audio path proper. Kept separate because the PERF
        // line above is already ~190 chars and Debug::log truncates at 255.
        //   int   — DAC samples actually produced (nominal GS_INT_HZ = 37500)
        //   ring  — consumer-side depth watermarks, of GS_RING_SIZE entries
        //   und   — ring found empty, previous sample repeated (audible)
        //   part  — short drain: fewer entries than the 1.2 the 6:5 needs
        //   full  — producer refused: ring >=7/8, that GS time is shed
        //   clip  — output clamped at 0/255 in gs_to_u8
        //   rate  — where the adaptive drain controller settled; it should
        //           track `int`, and pinning at 36375/38625 means the ±3%
        //           bound was hit and underruns are no longer being absorbed
        // Starvation reads as int well below 37500 with und>0; a mix that is
        // simply too hot reads as clip>0 with int on target — different bug.
        Debug::log("PERF-A: int=%u/%u ring=%u..%u/%u und=%u part=%u full=%u clip=%u rate=%u",
                   (unsigned)int_hz,
                   (unsigned)GS_INT_HZ,
                   (unsigned)rmin,
                   (unsigned)rmax,
                   (unsigned)GS_RING_SIZE,
                   (unsigned)rund,
                   (unsigned)rpart,
                   (unsigned)rfull,
                   (unsigned)clip,
                   (unsigned)s_drain_rate);
    }
#endif  // GS_PERF_TRACE
}

// ── s_cpu callback-pointer guard ───────────────────────────────────────────────
// hw 2026-09-16 (m1p2 + NeoGS, Z-Player): core1 took a UsageFault INVSTATE
// (CFSR=0x00020000) inside z80_run() twice, both times on an indirect call
// through one of the Z80 struct's callback pointers — once to 0x00000000 from
// `LD A,(IY+d)` (the `read` hook), once to the address of a data object from
// `IN A,(n)` (the `in` hook). After the fault core1 parks in sigbus_handler for
// ever, which is exactly what the NGS_TRACE line reports as pe/px frozen with
// rs stuck at PUMPING: pump() never returns, the GS-Z80 PC stops wherever it
// was, the ZX half keeps running, F11 cannot help (ngsReset only LATCHES a
// request core1 has to consume) and only a reboot recovers.
//
// The writer is NOT identified yet, so this does not pretend to be the fix. It
// verifies the eight hooks step() can dispatch through, reports the first few
// corruptions with everything needed to name the culprit, and repairs them so
// the session survives instead of losing core1 — i.e. it converts a permanent
// freeze into a log line. If it never fires, the corruption is somewhere else
// in s_cpu (or `self` itself is wrong) and that is worth knowing too.
//
// Cost: eight loads and compares, and deliberately NOT per pump() call — the
// check sits at the step() call site, which the 128-T credit floor already
// gates to ~150k/s against pump's ~1M/s.
static uint32_t s_cpu_hook_fixes = 0;

static inline bool __not_in_flash_func(gs_cpu_hooks_ok)() {
    return s_cpu.fetch_opcode == gs_cb_fetch_opcode
        && s_cpu.fetch        == gs_cb_fetch
        && s_cpu.read         == gs_cb_read
        && s_cpu.write        == gs_cb_write
        && s_cpu.in           == gs_cb_in
        && s_cpu.out          == gs_cb_out
        && s_cpu.nop          == gs_cb_nop
        && s_cpu.inta         == gs_cb_inta;
}

// Cold path: flash is fine here, and Debug::log truncates at 256 bytes, so
// report a bitmask plus the FIRST offending pair rather than all eight.
static void gs_cpu_hooks_repair() {
    unsigned mask = 0, bit = 0;
    void *bad = nullptr, *exp = nullptr;
#define GS_HOOK_CHK(field, ref)                                              \
    do {                                                                     \
        if ((void*)s_cpu.field != (void*)(ref)) {                            \
            if (!mask) { bad = (void*)s_cpu.field; exp = (void*)(ref); }     \
            mask |= 1u << bit;                                               \
            s_cpu.field = (ref);                                             \
        }                                                                    \
        bit++;                                                               \
    } while (0)
    GS_HOOK_CHK(fetch_opcode, gs_cb_fetch_opcode);   // bit 0
    GS_HOOK_CHK(fetch,        gs_cb_fetch);          // bit 1
    GS_HOOK_CHK(read,         gs_cb_read);           // bit 2
    GS_HOOK_CHK(write,        gs_cb_write);          // bit 3
    GS_HOOK_CHK(in,           gs_cb_in);             // bit 4
    GS_HOOK_CHK(out,          gs_cb_out);            // bit 5
    GS_HOOK_CHK(nop,          gs_cb_nop);            // bit 6
    GS_HOOK_CHK(inta,         gs_cb_inta);           // bit 7
#undef GS_HOOK_CHK
    s_cpu_hook_fixes++;
    // Rate-capped: the first eight carry the evidence, after that only count —
    // a per-step() log would itself take core1 down (Debug::log from core1 is
    // milliseconds).
    if (s_cpu_hook_fixes <= 8) {
        Debug::log("GS: s_cpu hooks CORRUPT bad=%02X first=%p exp=%p "
                   "PC=%04X SP=%04X cfg0=%02X mpag=%02X n=%lu - repaired",
                   mask, bad, exp,
                   (unsigned)Z80_PC(s_cpu), (unsigned)Z80_SP(s_cpu),
                   (unsigned)s_ngs_cfg0, (unsigned)s_ngs_mpag,
                   (unsigned long)s_cpu_hook_fixes);
    }
}

void __not_in_flash_func(GS::pump)() {
    if (!enabled) return;
    // NeoGS cold-boot hold: the fw's SD boot path (loader looks for NEOGS.ROM
    // on the card) posts sector requests into the core0 mailbox, but during
    // ESPectrum::setup nothing pumps NgsSd::service() yet — the loader burned
    // >1.2M SPI exchanges polling busy filler (hw log 2026-08-04) and the
    // whole boot took 3-4 s. Hold the GS-Z80 until the first ESPectrum::loop
    // iteration (ngsBootRelease), when the mailbox is actually serviced.
    GS_DBG_PUMP(gs_dbg_pump_entries++);
    if (s_ngs_boot_hold) {
        s_pump_last_us = time_us_32();       // no giant dt on release
        GS_DBG_PUMP(gs_dbg_pump_exits++);
        return;
    }
    // Idle-throttled: the core1 loop calls pump() ~1M/s and every call paid the
    // lock + pacing arithmetic for 1/8 of the credit (hw 2026-09-07: 863k
    // calls/s at idle=26%). Back off GS_IDLE_BACKOFF_US after an empty call —
    // far under the 1 ms dt clamp, so no GS time is dropped.
    if (s_idle_throttled && (int32_t)(time_us_32() - s_idle_next_us) < 0) {
        GS_DBG_PUMP(gs_dbg_pump_exits++);
        return;
    }
    if (!gs_try_begin_pump()) { GS_DBG_PUMP(gs_dbg_pump_exits++); return; }
#if NGS_SRAM_PAGES > 0
    if (__builtin_expect(s_lend_cmd != 0, 0)) ngs_lend_service();   // the eLeMeNt's arena pages (GS::shLend)
#endif
    GS_PERF(s_perf_pump_calls++);
    // Wall-clock-locked pacing. Independent of how fast the emulator can
    // crunch instructions — we always advance GS-Z80 time at exactly
    // GS_CLOCK_HZ T-states per real second. With INSN handlers placed in
    // SRAM, the emulator runs faster than 12 MHz wall-clock; without this
    // gate the producer overshoots ring writes and audio glitches.
    //
    // s_pump_last_us holds the last wall-time we actually advanced from.
    // Each call computes elapsed_us, converts to T-states (12 T/µs), and
    // hands that to step(). Cap the chunk so a single huge pause (e.g.
    // OSD overlay, debug log) doesn't make us run thousands of INTs in
    // one batch — clamp to 1 ms = 12000 T-states.
    uint32_t now = time_us_32();
    if (s_pump_last_us == 0) s_pump_last_us = now;
    uint32_t dt_us = now - s_pump_last_us;
    if (dt_us == 0) {
        gs_end_pump();
        return;
    }
    GS_PERF(if (dt_us > s_perf_dt_max) s_perf_dt_max = dt_us);
    // Accumulate fractional T-states and coalesce tiny 1-us calls. At 504 MHz
    // the core1 loop can call pump() so often that running z80_run() in 12-13T
    // slices spends too much time in dispatch overhead; debug/perf tracing hid
    // this by accidentally spacing calls out. Keep the exact wall-clock rate,
    // but execute in modest chunks.
    // NeoGS turbo-boot: until the firmware announces its dispatcher, run the
    // GS-Z80 several times faster than wall clock. Its boot is a long SD walk
    // (the loader looks for NEOGS.ROM before falling back to the flash image)
    // that took 3.3 s of real time here — and host software started inside
    // that window fails to detect the card, which is exactly the "wait a
    // while after power-on or GS isn't found" symptom. Nothing observable
    // depends on boot-phase timing: no audio is being produced yet and the
    // host handshake is level-based, not timed. The moment the dispatcher is
    // up we drop back to exact wall-clock pacing (sound timing must stay
    // authentic). Real hardware has no such window — its 24 MHz Z80 and
    // direct SPI finish this before the Spectrum finishes its own reset.
    //
    // The conversion is Q16 fixed point on purpose. This runs 265k-1.1M times
    // a second (hw 2026-08-06: 1.11M/s while the fw idles at 20 MHz, 265k/s
    // under Neo8 at 24 MHz), so what used to be here — a 64-bit multiply plus
    // TWO 64-bit divisions by 1000000, plus a 32-bit divide for the cap below —
    // was costing more core1 time than the 1% by which 24 MHz was missing its
    // target. s_t_per_us_q16 is precomputed by setClock(); the whole update is
    // now one 32-bit multiply and two shifts.
    uint32_t q16 = s_t_per_us_q16;
    int32_t  cap = s_credit_cap;
    uint32_t dt_cap = s_dt_cap_us;           // clamp: max 1 ms of GS time per pump (more when ahead, setAhead)
    // Turbo-boot is OFF while the TS-Conf renderer has core1: at 8x the boot
    // wanted more of this core than the renderer could spare, and a card
    // rebooting under a running demo (F11, a boot with a title autoloaded) cost
    // it ~6 s at 42 FPS. At 1x the boot takes ~50 s on the slack instead — the
    // trade CLAUDE.md already records for a card booting under a heavy scene.
    // The common case, a program load, no longer reboots the card at all
    // (ESPectrum::resetForLoad), so this is the safety net, not the fix.
    // ...unless the HOST is waiting for the card: a program that reset it via
    // GSCTR (#33) and polls #BB for the answer (WC's GS Player, 10 s timeout)
    // gets a card that boots in ~2 s at 8x, where the 1x boot under a TEXT-mode
    // WC desktop took 15+ s — hostActive() is the same "the guest is talking to
    // it" test the render-priority rule uses, so a card rebooting under a demo
    // that ignores it still boots on the slack (2026-09-21).
    if (s_ngs && !g_gs_main_loop && (!g_ts_c1_live || GS::hostActive())) {   // turbo-boot: 8x wall clock
        q16 <<= 3;
        cap <<= 3;
        // 8x the rate needs 8x the headroom before dt_us * q16 overflows 32
        // bits; 250 µs still buys the boot 2 ms of GS time per call.
        dt_cap = 250;
    } else {
        // Idle throttle (see GS_IDLE_US): card unobserved → 1/8 wall clock.
        // "Unobserved" is not "idle": TheLink parks the host, makes no sound and
        // lets its UPLOADED card code prepare the next effect (ZX-DMA reads of
        // host RAM, PC 0x59xx) — the throttle then ran that work at 1/8 and the
        // tunnel came 1-3 s late (hw log 2026-09-21: `idle throttle off (episode
        // 515)` right where the effect finally started). So the third condition:
        // the fw's own dispatcher idle loop must have polled ZXSTAT within the
        // last 100 ms (s_fw_idle_polls, PC 0x0270/0x0281 — it polls once per INT
        // period there, still every ~200 us when throttled). Uploaded code never
        // does, whatever its ports and DAC look like.
        static uint32_t fw_idle_last = 0, fw_idle_seen_us = 0;
        if (s_fw_idle_polls != fw_idle_last) { fw_idle_last = s_fw_idle_polls; fw_idle_seen_us = now; }
        const bool idle = g_gs_main_loop
                       && (uint32_t)(now - fw_idle_seen_us)   <= 100000u
                       && (uint32_t)(now - s_host_last_us)  > GS_IDLE_US
                       && (uint32_t)(now - s_out_change_us) > GS_IDLE_US;
        if (idle != s_idle_throttled) {
            s_idle_throttled = idle;
            GS::idleThrottled = idle;
            if (idle) s_idle_entries++;
        }
        if (idle) {
            q16 >>= GS_IDLE_SHIFT;
            cap >>= GS_IDLE_SHIFT;
            GS_PERF(s_perf_idle_calls++);
        }
    }
#if HOST_BUILD
    // A PC thread, not a core of its own: the OS may leave it unscheduled for
    // several ms, and every microsecond past the clamps below is GS time lost (the
    // music plays slow - 94% measured). Allow 20 ms of catch-up instead.
    dt_cap = 20000;
    cap = (int32_t)(((uint64_t)q16 * 20000u) >> 16);
#endif
    if (dt_us > dt_cap) {
        GS_PERF(s_perf_dt_clamps++);
        dt_us = dt_cap;
    }
    // 64-bit product (one umull): dt_us * q16 overflows 32 bits past ~3 ms at 20 MHz,
    // and the ahead mode (setAhead) lets a gap of s_ahead_ms count in full.
    const uint64_t scaled = (uint64_t)dt_us * q16 + s_pump_frac_t;
    s_pump_credit_t += (int32_t)(scaled >> 16);
    s_pump_frac_t = (uint32_t)scaled & 0xFFFFu;
    s_pump_last_us = now;
    GS_PERF(gs_pump_last_us = now);
    if (__builtin_expect(s_ahead_inject_t != 0, 0)) { s_pump_credit_t += (int32_t)s_ahead_inject_t; s_ahead_inject_t = 0; }
    // Bound the backlog. Under a genuine capacity deficit (hw: HDMI-audio ISR
    // load at 378 MHz leaves ~16.6M T/s of core1 for a 20 MHz GS) the credit
    // would otherwise grow without limit — observed climbing ~3.3M/s — and any
    // later quiet moment would "catch up" through seconds of GS time in one
    // burst. Cap at ~2 ms of GS time: enough to ride normal jitter, small
    // enough that a capacity-bound GS simply runs slow and sheds the rest.
    // (Under hw A/B test 2026-07-27: one 504 MHz listen reported it worse,
    // a retest didn't reproduce — if 504 regresses again, look HERE first.)
    // `cap` was picked above (precomputed by setClock, shifted for turbo-boot).
    if (s_pump_credit_t > cap) s_pump_credit_t = cap;
    GS_PERF(if (s_pump_credit_t > s_perf_credit_max) s_perf_credit_max = s_pump_credit_t);

    constexpr int GS_PUMP_MIN_TSTATES = 128;
    if (s_pump_credit_t < GS_PUMP_MIN_TSTATES) {
        if (s_idle_throttled) s_idle_next_us = now + GS_IDLE_BACKOFF_US;
        gs_end_pump();
        return;
    }

    // Ring-fill safety: if consumer fell badly behind (shouldn't happen
    // when wall-clock paced), don't push more or we'll overrun.
    uint32_t used = s_ring_wpos - s_ring_rpos;
    if (used >= (GS_RING_SIZE * 7 / 8)) {
        if (s_pump_credit_t > (int32_t)GS_INT_PERIOD) {
            s_pump_credit_t = (int32_t)GS_INT_PERIOD;
        }
        GS_PERF(s_perf_pump_skip++);
        GS_PERF(s_perf_ring_full++);
        gs_end_pump();
        return;
    }

    // Drain the credit in BOUNDED chunks. Executing the whole backlog in one
    // step() keeps us inside pump() longer than the 1 ms dt-clamp above, so the
    // NEXT gap gets clamped and GS time is dropped — which rebuilds the backlog,
    // and the cycle self-sustains (hw 378 MHz + GS 20 MHz: 120-170 clamps/s,
    // GS pinned at ~19.5 MHz, audible as distortion; the same rig with no
    // clamping sustains a clean 20.0). A bounded chunk returns to the core1
    // loop in ~0.3 ms; the remaining credit drains over the next calls.
    constexpr int GS_PUMP_MAX_TSTATES = 4000;    // 0.2 ms of GS time @ 20 MHz
    const int want = s_pump_credit_t > GS_PUMP_MAX_TSTATES ? GS_PUMP_MAX_TSTATES
                                                           : s_pump_credit_t;
    // Callback-pointer guard — see gs_cpu_hooks_ok() above.
    if (__builtin_expect(!gs_cpu_hooks_ok(), 0)) gs_cpu_hooks_repair();
    int ran = step(want);
    s_pump_credit_t -= ran;
    if (s_pump_credit_t < -(int32_t)GS_INT_PERIOD) {
        s_pump_credit_t = -(int32_t)GS_INT_PERIOD;
    }
    GS_PERF(s_perf_tstates += (uint32_t)ran);
    (void)ran;
    gs_end_pump();
}

#if HOST_BUILD
// Host lockstep. On the board the GS-Z80 runs on core1 against the wall clock,
// while core0 emulates a ZX frame in a burst (a few ms) and then idles — so in
// guest time the card answers late, and every handshake costs the guest dozens
// of #BB polls. On a PC the burst is ~10x shorter still: Z-Player 5 reading a
// pattern (~1000 bytes, one round trip each) took ~16 guest frames instead of
// one ("hangs at every pattern change", 2026-10-25: TST 71680 in its stats).
// Here the card is advanced to the guest's own clock before every host access
// and once per frame, so it sees the host exactly as on hardware and none of
// the board's co-scheduling waits are needed (kGsLockstep below).
extern volatile uint64_t host_gs_busy_us;
extern "C" uint64_t gs_host_guest_t(uint8_t* mult);
static inline void gs_host_sd_service();
static uint64_t s_lk_prev_ts = 0;
static bool     s_lk_started = false;
static uint64_t s_lk_acc_q16 = 0;

// Turbo-boot on the host runs on the emulator's own thread, so 8x the card's clock
// is 8x its cost inside every guest frame: a NeoGS reboot (Z-Player resets the card
// at a track change) made frames late enough to drop V-Sync ticks, and the ZX audio
// lost a quarter of a second each time (2026-10-26: "GS 191476 int/s ... 60 V-Sync
// tick(s) dropped"). So the turbo part gets a wall-time budget: it refills at 40%
// of elapsed time (at most 8 ms banked), and a run past it ends with the extra
// credit dropped - the boot then continues at the card's normal speed.
static int64_t  s_lk_bucket_us = 8000;
static uint64_t s_lk_bucket_t = 0;
static bool     s_lk_turbo = false;

// Card T for `us` µs of guest time, at the turbo-boot rate when it applies.
static inline uint32_t gs_lk_q16() {
    uint32_t q16 = s_t_per_us_q16;
    s_lk_turbo = false;
    if (s_ngs && !g_gs_main_loop) {            // turbo-boot, as in pump()
        const uint64_t now = time_us_64();
        if (s_lk_bucket_t) s_lk_bucket_us += (int64_t)((now - s_lk_bucket_t) * 2 / 5);
        if (s_lk_bucket_us > 8000) s_lk_bucket_us = 8000;
        s_lk_bucket_t = now;
        if (s_lk_bucket_us > 0) { q16 <<= 3; s_lk_turbo = true; }
    }
    return q16;
}

static void gs_lk_run(int32_t floor_t) {
    if (!gs_try_begin_pump()) return;
    const uint64_t t0 = time_us_64();
    if (__builtin_expect(!gs_cpu_hooks_ok(), 0)) gs_cpu_hooks_repair();
    while (s_pump_credit_t >= floor_t) {
        if (s_lk_turbo && (int64_t)(time_us_64() - t0) > s_lk_bucket_us) {
            s_pump_credit_t = 0;                   // budget spent: drop the turbo excess
            break;
        }
        const int want = s_pump_credit_t > 4000 ? 4000 : s_pump_credit_t;
        const int ran = GS::step(want);
        s_pump_credit_t -= ran;
        GS_PERF(s_perf_tstates += (uint32_t)ran);
        GS_PERF(s_perf_pump_calls++);
        if (ran <= 0) break;
        if (s_pump_credit_t >= floor_t) gs_host_sd_service();  // card may wait on SD
    }
    if (s_pump_credit_t < -(int32_t)GS_INT_PERIOD) s_pump_credit_t = -(int32_t)GS_INT_PERIOD;
    const uint64_t spent = time_us_64() - t0;
    if (s_lk_turbo) s_lk_bucket_us -= (int64_t)spent;
    host_gs_busy_us += spent;
    gs_end_pump();
}

void GS::pumpGuest() {
    if (!enabled) return;
#if NGS_SRAM_PAGES > 0
    if (s_lend_cmd) ngs_lend_service();   // the eLeMeNt's arena pages: here the card runs on this thread
#endif
    // Monotonic guest clock: the per-frame counter wraps at the frame end, and a
    // frame with no host access would otherwise look like a few T (first cut:
    // GS at 13 of 20 MHz).
    uint8_t mult;
    const uint64_t tsn = gs_host_guest_t(&mult);
    if (!s_lk_started || tsn < s_lk_prev_ts) { s_lk_prev_ts = tsn; s_lk_started = true; return; }
    uint64_t d = tsn - s_lk_prev_ts;
    s_lk_prev_ts = tsn;
    if (d > 4000000u) d = 4000000u;            // a reset / pause: at most ~1 s at 3.5 MHz
    const uint32_t dT = (uint32_t)d;
    if (s_ngs_boot_hold || dT == 0) return;
    // guest µs = T * 2 / (7 << mult); card T = µs * q16 / 65536
    s_lk_acc_q16 += ((uint64_t)dT * gs_lk_q16() * 2u) / (7u << mult);
    s_pump_credit_t += (int32_t)(s_lk_acc_q16 >> 16);
    s_lk_acc_q16 &= 0xFFFFu;
    gs_lk_run(32);
}

// A core0 wait for the card (the boot gate): guest time stands still, so run
// the card on its own for a slice of wall time.
static void gs_lk_run_free() {
    s_lk_turbo = false;                        // not turbo time: the budget does not apply
    s_pump_credit_t += 2000;
    gs_lk_run(1);
}
static constexpr bool kGsLockstep = true;
#define GS_LK_SYNC() GS::pumpGuest()
#else
static constexpr bool kGsLockstep = false;
#define GS_LK_SYNC() ((void)0)
#endif

// Current stereo DAC mix, GS or NeoGS flavor. GS: Unreal stereo mix
// (L=0+1, R=2+3 with 50% cross-mix, /2 final scale). NeoGS: per GSCFG0 —
// 4ch (L=1,2 R=3,4), 8ch (L=1,2,5,6 R=3,4,7,8, sum halved to keep the
// full-scale range comparable), 4ch-panning (each channel × two volumes);
// INV7B flips bit 7 of the sample before scaling (signed samples).
static inline void __not_in_flash_func(gs_mix_lr)(int32_t& l, int32_t& r) {
    if (!s_ngs) {
        int32_t c0 = (int32_t)GS::reg_vol[0] * ((int32_t)GS::reg_ch[0] - 128);
        int32_t c1 = (int32_t)GS::reg_vol[1] * ((int32_t)GS::reg_ch[1] - 128);
        int32_t c2 = (int32_t)GS::reg_vol[2] * ((int32_t)GS::reg_ch[2] - 128);
        int32_t c3 = (int32_t)GS::reg_vol[3] * ((int32_t)GS::reg_ch[3] - 128);
        int32_t gl = c0 + c1;
        int32_t gr = c2 + c3;
        l = (gl + (gr >> 1)) >> 1;
        r = (gr + (gl >> 1)) >> 1;
        return;
    }
    uint8_t inv = (s_ngs_cfg0 & 0x80) ? 0x80 : 0x00;  // INV7B
    int32_t c[8];
    int nch = (s_ngs_cfg0 & 0x04) ? 8 : 4;
    for (int i = 0; i < nch; i++) {
        c[i] = (int32_t)(uint8_t)(GS::reg_ch[i] ^ inv) - 128;
    }
    if (s_ngs_cfg0 & 0x04) {          // 8CHANS: left 1,2,5,6 / right 3,4,7,8
        l = (c[0] * GS::reg_vol[0] + c[1] * GS::reg_vol[1]
           + c[4] * GS::reg_vol[4] + c[5] * GS::reg_vol[5]) >> 1;
        r = (c[2] * GS::reg_vol[2] + c[3] * GS::reg_vol[3]
           + c[6] * GS::reg_vol[6] + c[7] * GS::reg_vol[7]) >> 1;
    } else if (s_ngs_cfg0 & 0x40) {   // PAN4CH: ch1-4 × VOL{1,2,5,6}L/{3,4,7,8}R
        l = (c[0] * GS::reg_vol[0] + c[1] * GS::reg_vol[1]
           + c[2] * GS::reg_vol[4] + c[3] * GS::reg_vol[5]) >> 1;
        r = (c[0] * GS::reg_vol[2] + c[1] * GS::reg_vol[3]
           + c[2] * GS::reg_vol[6] + c[3] * GS::reg_vol[7]) >> 1;
    } else {                          // 4ch: left 1,2 / right 3,4
        l = c[0] * GS::reg_vol[0] + c[1] * GS::reg_vol[1];
        r = c[2] * GS::reg_vol[2] + c[3] * GS::reg_vol[3];
    }
}

int __not_in_flash_func(GS::step)(int tstates) {
    if (!enabled) return 0;
    if (s_ngs) {
        // Host GSCTR requests are consumed here, between z80_run chunks —
        // s_cpu must never be touched by core0 directly.
        if (s_ngs_grst_pending) {
            s_ngs_grst_pending = false;
            ngs_warm_reset();
        }
        // Raise the NMI only when the core is not still holding the
        // reject-latch from the PREVIOUS one, or it is silently swallowed:
        //
        //     if (REQUEST & Z80_REQUEST_REJECT_NMI) REQUEST = 0;        <-- !
        //     else if (REQUEST & Z80_REQUEST_NMI)   { take it; REQUEST = REJECT; }
        //
        // (Z80_redcode.c, modelling "the CPU does not accept a second NMI during
        // the NMI response".) The latch is consumed on the core's next request
        // evaluation — but `REQUEST = 0` wipes the whole word, so an NMI raised
        // in between is destroyed rather than deferred. We call z80_nmi() from
        // here, i.e. exactly at a z80_run chunk boundary, and a chunk ends
        // every INT period (~533 T-states), so a chunk that ends right after an
        // NMI response leaves the latch standing for the next step() to walk
        // into. Deferring costs at most one more step() — the latch cannot
        // survive a single instruction — and the host's request is never lost.
        //
        // hw 2026-08-07, TheLink at an effect change: ring ends
        // `... C01 W80 R80 N40 W0F R0F N40` — the first NMI answers (W0F), the
        // second produces nothing at all and the card stays in its own poll
        // loop at 0x59C5 while the ZX waits at 798B for a byte that the
        // swallowed NMI handler never wrote. That protocol is NMI-driven, so
        // one lost NMI is a permanent deadlock.
        //
        // The same `REQUEST = 0` can NOT lose our timer INT — settled by
        // reading the core, no test needed (2026-08-09; upstream redcode/Z80
        // HEAD still has the identical statement). While the reject latch
        // stands, IFF1 is 0: the NMI response sets both together and the latch
        // is consumed before the next instruction can execute, and z80_int()
        // only sets Z80_REQUEST_INT when IFF1=1 — so there is never an INT bit
        // under that wipe. The NMI response itself (`REQUEST = REJECT`) does
        // overwrite an already-pending INT bit, but INT_LINE stays asserted
        // until gs_cb_inta deasserts it at INTA, and RETN/EI re-derive the bit
        // from the line (`if ((IFF1 = IFF2) && INT_LINE) REQUEST |= INT`) —
        // which is also just the real chip: IFF1=0 blocks INT for the whole
        // NMI handler anyway. Only a handler exiting with plain RET (IFF1
        // stuck 0) would strand it, and that strands real hardware equally.
        if (s_ngs_nmi_pending && !(s_cpu.request & Z80_REQUEST_REJECT_NMI)) {
            s_ngs_nmi_pending = false;
            z80_nmi(&s_cpu);
        }
    }
    int remaining = tstates;
    int total_ran = 0;
    while (remaining > 0) {
        // until_int can legitimately be 0 or negative-as-unsigned: the INT
        // block below runs z80_run(32) AFTER the period check, so the timer
        // can land exactly on (or past) GS_INT_PERIOD, and NeoGS additionally
        // rewrites GS_INT_PERIOD live when the firmware changes CKSEL.
        // A 0-length chunk makes z80_run return 0, `ran` stay 0 and `remaining`
        // never shrink — core1 then spins inside step() forever holding the
        // pump lock: the GS-Z80 freezes mid-instruction (PC frozen, 0.0 MHz)
        // while the host polls #BB for a command nobody will ever fetch. That
        // is the "GS not found unless you wait after start / ZP4 and NPL hang"
        // bug (hw 2026-08-05: pe/px counters froze with rs=PUMPING, dtmax 99 s);
        // it only ever unstuck itself because a later GS::reset() zeroed the
        // timer under the spinning loop.
        uint32_t until_int = (GS_INT_PERIOD > s_int_timer_ts)
                           ? (GS_INT_PERIOD - s_int_timer_ts) : 0;
        uint32_t chunk = (remaining < (int)until_int) ? (uint32_t)remaining : until_int;
        if (chunk == 0) chunk = 1;      // never call z80_run(0)
        zusize ran = z80_run(&s_cpu, chunk);
        if (ran == 0) ran = chunk;
        s_int_timer_ts += ran;
        remaining -= (int)ran;
        total_ran += (int)ran;
        if (s_int_timer_ts >= GS_INT_PERIOD) {
            // 37500 Hz tick: DAC sample capture always; CPU INT every tick on
            // GS, every s_ngs_int_div ticks on NeoGS (TIM_FRQ) when enabled.
            s_int_timer_ts -= GS_INT_PERIOD;
#if NGS_SRAM_PAGES > 0
            // NeoGS SRAM page cache: sample the card PC on the 37.5 kHz tick (not
            // the INT ack — TheLink's card runs with its timer INT disabled).
            if (s_sh_buf[0]) {
                for (int src = 0; src < 2; src++) {      // the page the card executes, the page it last wrote
                    const uint16_t p = s_slot_pg[src ? (s_wr_slot & 7) : (Z80_PC(s_cpu) >> 13)];
                    if (!p) continue;
                    int j = 0, lo = 0;
                    for (; j < 8 && s_hot_pg[j] != p; j++)
                        if (s_hot_hits[j] < s_hot_hits[lo]) lo = j;
                    if (j == 8) { j = lo; s_hot_pg[j] = p; s_hot_hits[j] = 0; }
                    s_hot_hits[j]++;
                }
                if (++s_sh_samples >= NGS_SH_SAMPLES) ngs_sh_rebalance();
            }
#endif
            int_count++;
            GS_PERF(s_perf_ints++);
            bool fire_int = true;
            if (s_ngs) {
                fire_int = false;
                if (++s_ngs_int_cnt >= s_ngs_int_div) {
                    s_ngs_int_cnt = 0;
                    s_ngs_intreq |= 0x01;              // timer request latch
                    if (s_ngs_intena & 0x01) fire_int = true;
                }
            }
            // Level-triggered INT: assert only once per period; gs_cb_inta
            // deasserts when the Z80 acknowledges it. If firmware is in DI
            // when the period fires, INT_LINE stays high until EI executes
            // (redcode's EI: if (INT_LINE) REQUEST |= Z80_REQUEST_INT).
            // This matches real GS hardware and Unreal Speccy's int_pend model.
            if (fire_int && !s_int_pending) {
                s_int_pending = true;
                z80_int(&s_cpu, Z_TRUE);
            }
            zusize ran_int = z80_run(&s_cpu, 32);
            if (ran_int == 0) ran_int = 32;
            s_int_timer_ts += ran_int;
            remaining -= (int)ran_int;
            total_ran += (int)ran_int;

            // Capture DAC snapshot into ring.
            int32_t l, r;
            gs_mix_lr(l, r);
            // NeoGS: sum in the VS1011's output (already half-scaled) — the
            // real card mixes DAC and MP3 in the output amp.
            if (s_ngs) NgsMp3::mixTick(l, r);
            uint32_t w = s_ring_wpos;
            s_ring_L[w & GS_RING_MASK] = (int16_t)l;
            s_ring_R[w & GS_RING_MASK] = (int16_t)r;
            // DMB: ring data must be written before wpos is visible to the
            // consumer on core0 (pcm_call_inner timer IRQ).
            __dmb();
            s_ring_wpos = w + 1;

            // (Periodic IRQ-rate log disabled: Debug::log on core1 itself
            //  caused ~4ms blocking that confused jitter measurement.)
        }
    }
    return total_ran;
}

// NeoGS: the GS-Z80 (core1) may be blocked inside the firmware's SD wait
// loop while the ZX side polls #BB/#B3 — exactly the window where the sector
// mailbox needs core0. Servicing from the host port handlers (all core0, the
// same context that runs FatFs elsewhere) bounds SD latency by the guest's
// poll rate instead of the 20 ms frame period; cheap no-op when idle. Same
// pattern as ZiFi's cdcPump call sites.
static inline void gs_host_sd_service() {
    if (GS::neogs && NgsSd::pending()) NgsSd::service();   // inline test: no flash call per poll
}

// The host waits below hold core0 inside one OUT/IN, and a guest uploading to the
// card hits them back to back: with the card throttled the FIFO-full spin in
// hostWriteB3 alone (0.5 ms a byte) kept the main loop away for ~325 ms at a time
// and the Bluetooth A2DP stream starved (hw 2026-10-30, PC sampler). Waits only,
// never the plain port path. Defined by BtHost on W builds (self-limited to one
// pass per 2 ms); absent elsewhere.
extern "C" void gs_host_wait_hook(void) __attribute__((weak));
static inline void gs_host_wait() {
    gs_host_sd_service();
    if (gs_host_wait_hook) gs_host_wait_hook();
}

// Unproductive-poll pacing state (see the comment in hostReadBB). Reset by any
// host write and by every visible status change.
static uint8_t  s_bb_pace_last    = 0xFF;
static uint32_t s_bb_pace_streak  = 0;
static uint32_t s_bb_pace_t0_us   = 0;   // wall time at episode start
static uint32_t s_bb_pace_goal_us = 0;   // guest time elapsed in the episode, µs
static uint32_t s_bb_pace_prev_ts = 0;   // CPU::tstates at the previous poll
// The ZX-side guest clock, for converting the poll's T-states to real µs —
// same C-linkage pattern as gs_host_z80_pc (implemented in Ports.cpp; not an
// ESPectrum.h include, which would drag half the emulator's headers in here).
extern "C" uint32_t* g_gs_host_tstates;   // Ports.cpp: CPU::tstates
extern "C" uint32_t* g_gs_host_sif;       // CPU::statesInFrame
extern "C" uint8_t*  g_gs_host_mult;      // ESPectrum::multiplicator
extern "C" bool*     g_gs_host_maxsp;     // ESPectrum::maxSpeed
extern "C" int64_t*  g_gs_host_target;    // ESPectrum::target (us per frame)
extern "C" int64_t*  g_gs_host_t0;        // ESPectrum::ts_start (frame start, us)
// True when the frame's wall clock has reached the guest's position in it: the guest
// is not ahead of real time, so the #BB pacing has nothing to give back. No division
// (a 64-bit one is a flash libgcc call): el * sif >= tsn * target.
// The guest's frame does not get the whole period: core0 also spends part of every
// frame outside it (g_frame_ovh_us, ESPectrum.cpp: pre + post of the LAST frame — audio
// write, mix, EndFrame's tail). Pacing the poll against the whole period held the
// guest at real time and left that work no room: TheLink's dragon (hw 2026-12-03,
// [NEG3] loop 18.0 + post 3.07 ms (mix 2.7) = 21.1 ms of 20.48, the #BB waits
// 1.1 ms/frame). So the guest's T-state position maps onto target - overhead.
// A fixed 1 ms lead was tried first and did nothing there: the guest needs ~3.
extern "C" volatile uint32_t g_frame_ovh_us;
static inline bool gs_host_frame_behind(uint32_t tsn, uint32_t sif) {
    int64_t target = *g_gs_host_target;
    if (!sif || target <= 0) return true;
    uint32_t ovh = g_frame_ovh_us;
    if (ovh > (uint32_t)(target / 2)) ovh = (uint32_t)(target / 2);   // a stray long frame (OSD, SD burst)
    target -= ovh;
    // time_us_64 is a flash call; the frame-relative difference fits 32 bits.
    const int32_t el = (int32_t)(time_us_32() - (uint32_t)*g_gs_host_t0);
    if (el <= 0) return false;
    return (uint64_t)(uint32_t)el * sif >= (uint64_t)tsn * (uint64_t)target;
}

// core0 (the g2h consumer): drop the replies a get-and-set read declared dead
// (s_g2h_dead), keeping the newest as the latch the host reads next.
static void ngs_g2h_purge_dead() {
    uint32_t d = s_g2h_dead;
    uint32_t r = s_g2h_r;
    if ((int32_t)(d - r) <= 0) return;
    GS::reg_data_gs = s_g2h_buf[(d - 1) & GS_G2H_MASK];
    s_g2h_r = d;
    gs_hs('X', GS::reg_data_gs, GS::reg_status);
    if (gs_hs_idle()) gs_d7_clear_recheck();
}

uint8_t GS::hostReadB3() {
    GS_LK_SYNC();
    GS_PERF(s_perf_h_b3r++);
    gs_host_touch();
    s_bb_pace_streak = 0;  // host made progress — new poll episode
    gs_host_sd_service();
    uint8_t v;
    // The host's view of D7 drops on this read (s_host_d7_off). Raised BEFORE the
    // data is taken, never after: core1 clears it with every reply it produces, and
    // setting it last let a reply that landed between the read and the store be
    // masked for good — the card sat in its send loop with st=80 while the host
    // polled #BB for a D7 it never saw (ZP4 hung mid-module, hw 2026-10-02).
    s_host_d7_off = 1;
    __dmb();
    if (s_ngs) {
        ngs_g2h_purge_dead();
        // One exchange takes the byte AND its flag (see s_g2h). Empty means the
        // card has not answered yet: return the latch unchanged, as hardware
        // would, and leave the flags alone.
        uint32_t r = s_g2h_r;
        __dmb();
        if (r != s_g2h_w) {
            v = s_g2h_buf[r & GS_G2H_MASK];
            s_g2h_r = r + 1;
            s_card_reply_bit = !gs_g2h_empty();   // delivered: bit follows queue
        } else {
            v = reg_data_gs;   // nothing pending: hold the latch
        }
        reg_data_gs = v;
        // D7 remains the single stored bit the firmware has always seen; it
        // just has to account for both directions now — a queued reply byte or
        // an unread host byte keeps it up.
        if (gs_hs_idle()) gs_d7_clear_recheck();
        // ...the HOST's view of the flag stays down only while no reply is left,
        // even with its own byte still queued for the card (s_host_d7_off).
        if (!gs_g2h_empty()) s_host_d7_off = 0;
    } else {
        v = reg_data_gs;
        __dmb();  // consume data before clearing the flag
        uint32_t fifo_used = s_host_fifo_w - s_host_fifo_r;
        // D7 is multiplexed: "GS→host response ready" (set by firmware OUT 03)
        // AND "host→GS FIFO non-empty" (set by hostWriteB3). Only clear if the
        // FIFO is empty — otherwise firmware loses the FIFO indicator and never
        // drains. Z-Player's tight OUT B3/IN B3 pattern hits this race.
        if (fifo_used == 0) {
            gs_status_and(&reg_status, ~0x80u);
        }
        // ...but the HOST's read clears the flag it sees regardless (zxbus.v; the
        // classic card's latch logic is the same): Dune II's gs_probe (v1.1.0)
        // reads #B3 right after its own write and wants D7 = 0 (s_host_d7_off,
        // raised at the top of this function).
    }
    gs_hs('R', v, reg_status);
    gs_trace_host(TR_B3r, v, reg_status);
    return v;
}

#if NGS_TRACE
// Host-side #BB spin sampler. NPL's protocol is three near-identical 3-byte
// poll loops (WC waits for the command bit to clear, WN for the data bit to
// set, WD for it to clear — face_play.a80), and when the player wedges, WHICH
// one it is in decides where to look: WC = the card never took the command,
// WN = it never answered, WD = it never consumed our byte. The host PC plus the
// status byte separate them. Sampled once every 4096 polls, so the cost stays
// invisible on a path that runs >100k/s, and cheap enough to leave always on —
// this is a hang diagnostic, and hangs do not wait for a debug build.
volatile uint16_t gs_dbg_bb_pc = 0;
volatile uint16_t gs_dbg_bb_ret = 0;
volatile uint8_t  gs_dbg_bb_st = 0;
volatile uint32_t gs_dbg_bb_polls = 0;

// Where the GS-Z80 itself is parked. The host-side PC says which handshake the
// ZX is waiting on; this says what the card is doing instead of answering, and
// the two together are what turn "it hung" into an address to look up.
uint16_t gs_dbg_gs_pc(void);

#endif  // NGS_TRACE

// Rot-flush state for hostReadBB (core0-only).
static uint32_t s_bb_rot_r     = 0;
static uint32_t s_bb_rot_polls = 0;
static uint32_t s_bb_rot_us    = 0;

// How many card-side status polls prove "the card is idle-spinning, not busy".
// A GS-Z80 at 20 MHz runs NPL's `IN A,(ZXSTAT)/RLA/JR C` (~27 T) about 740k
// times a second, so this is ~27 ms of pure polling inside a >=250 ms window;
// a card inside COM_FAT/LDMOD polls zero times no matter how long it takes.
#define GS_ROT_MIN_POLLS 20000u

// Baselines captured at each host command write, for the stale-command flush
// below. Written on core0, read on core0; the counters they sample are core1's.
static uint32_t s_cmd_w_reads = 0;
static uint32_t s_cmd_w_acks  = 0;
static uint32_t s_cmd_w_polls = 0;

// RAM (.gsovl, loaded whenever GS::enabled — both callers test it): TheLink's dragon
// polls #BB ~72k times a second, and from flash each read cost ~610 ns of core0
// (hw 2026-12-03 [BBT]: 0.9 ms a frame before any pacing).
uint8_t __not_in_flash_func(GS::hostReadBB)() {
#if GS_BB_PROBE
    const uint32_t bbt0 = time_us_32();
#endif
    GS_LK_SYNC();
#if NGS_TRACE
    if ((++gs_dbg_bb_polls & 0xFFFu) == 0) {
        gs_dbg_bb_pc = gs_host_z80_pc();
        gs_dbg_bb_ret = gs_host_z80_ret();
        gs_dbg_bb_st = reg_status;
    }
#endif
    GS_PERF(s_perf_h_bbr++);
    gs_host_touch();
    gs_host_sd_service();
    // Stale-COMMAND flush — the twin of the rot flush below, on the D0 side,
    // and gated on the same card-side liveness signal for the same reason.
    //
    // D0 is a plain flip-flop in the RTL: set by the host's OUT #BB, cleared by
    // ANY card access to port 05 (zxbus.v ~356 command_bit, ports.v
    // port05_wrrd), and `IN (01)` touches neither — a card may acknowledge a
    // command it never read, and a spare "clear whatever is there" OUT (05) is
    // legal and harmless. gsio_clr_cbit re-raises D0 while the FIFO still holds
    // an unread command, which is an emulator crutch for our slow card; for a
    // card that never reads commands it makes the byte immortal and D0 can
    // never fall. Z-Player 5's card-side clock measurer is exactly that card:
    // its uploaded routine at 5B00 waits for D0 on the STATUS port (`IN A,(04)
    // / RRCA / JR NC`), runs an IM2 interrupt-counting loop (its `CLK: MHz`
    // readout), answers with OUT (03) and clears the bit with OUT (05) — it
    // never touches port 01, having no use for the command byte, only for the
    // fact that one arrived. The ZX then spun in its own `IN A,(#BB) / RRCA /
    // JR C` wait at 84F1 (the author's WCC) while the card sat in its
    // reply-send wait at 5B59: status=81, command=FC, both CPUs stuck (hw
    // 2026-08-11 — "jumping to the RET at #84F6 makes it start" skips WCC).
    //
    // Conditions, all three load-bearing: the card ACKNOWLEDGED since this
    // command was written (so hardware's flip-flop is down and only the crutch
    // is holding ours up — without this we would clear a bit a real card keeps
    // set, and every host that reads D0 as "command accepted" would run ahead);
    // it has NOT read the command port since (it is not dispatching this one);
    // and it has spun through GS_ROT_MIN_POLLS status polls meanwhile, which is
    // what separates "not going to read it" from "busy" — a dispatcher takes a
    // command within a handful of polls, a card inside SD/FAT work polls zero
    // times however long it takes. Nothing is destroyed: dropping the unread
    // FIFO entries just falls back to reg_command, which IS the hardware latch,
    // so a card that does read port 01 afterwards still gets the newest byte.
    //
    // Do NOT move this into gsio_clr_cbit as a test on how the card acked:
    // unpaired acknowledges are legal and occur in normal FH1/NEO8 operation,
    // and making the ack path conditional on them broke both, twice (hw
    // 2026-08-11: eating one queued command per unpaired ack; then suppressing
    // the re-raise and collapsing the queue on one).
    if ((reg_status & 0x01u) && s_cmd_fifo_r != s_cmd_fifo_w &&
        s_cmd_acks != s_cmd_w_acks && s_cmd_reads == s_cmd_w_reads &&
        (uint32_t)(s_zxstat_polls - s_cmd_w_polls) >= GS_ROT_MIN_POLLS) {
        s_cmd_fifo_r = s_cmd_fifo_w;
        gs_status_and(&reg_status, ~0x01u);
        gs_hs('S', reg_command, reg_status);
    }
    // NeoGS stale-blast rot flush. ZP4 blasts a block into #B3 with NO
    // command and then polls #BB until D7 clears ("card consumed my data").
    // On real hardware a single card read of port 02 drops data_bit and the
    // host proceeds; here a QUEUE holds D7 up until the backlog is consumed,
    // and an idle fw dispatcher never reads the data port — the host used to
    // be unstuck only by an accidental drain through the shared-D7 phantom
    // path, which the reply-bit fix correctly closed (hw 2026-08-10: ZP4
    // stalled for minutes at start, then recovered via its own timeout + the
    // pre-command >16 flush). If the backlog has not moved for >250 ms while
    // the host is polling status, it is rotting garbage by definition — a
    // live FH1-style stream is consumed continuously and never trips this.
    //
    // "By definition" was WRONG, and time alone can never establish it: the
    // card is regularly busy for far longer than 250 ms with a perfectly live
    // host byte queued (NPL regression, 2026-08-11 — hangs on a track switch,
    // music playing, keyboard dead). NPL's dispatcher (play_on_ngs.a80 OPROS)
    // reaches `CALL Z,LD_MOD` between commands, and LD_MOD loads a whole
    // module off SD through COM_FAT/LDMOD — hundreds of milliseconds, often
    // seconds. Meanwhile the ZX side of NAMELNG has already written its
    // function byte (`OUT_GSDAT 0x11`) BEFORE the command (`OUT_GSCOM 0x1F`)
    // and is spinning in WC on #BB for the whole load. The flush destroyed
    // that parameter; the card came back, took the command and executed the
    // unconditional `IN A,(ZXDATRD)` at OPROS.L3 (no WDY — the byte is meant
    // to be sitting in the latch), read a stale s_p02_latch peek instead and
    // dispatched a wrong function or none at all, so the 256 name bytes were
    // never sent and the host waited in INI_E's WN forever. The card's own
    // INT-driven mixer keeps the music playing throughout, which is exactly
    // what the bug looks like from the outside.
    //
    // So the flush additionally requires the CARD to be idle-spinning on
    // status (GS_ROT_MIN_POLLS) rather than merely slow, no command pending
    // (a pending command means the card still owes us a dispatch and the
    // backlog is its parameters), and no reply mid-flight.
    if (s_ngs) {
        uint32_t pp = s_h2c_pops;
        if (s_host_fifo_r == s_host_fifo_w) {
            s_bb_rot_us = 0;
        } else {
            uint32_t now = time_us_32();
            if (pp != s_bb_rot_r || s_bb_rot_us == 0) {
                s_bb_rot_r     = pp;
                s_bb_rot_polls = s_zxstat_polls;
                s_bb_rot_us    = now ? now : 1;
            } else if (now - s_bb_rot_us > 250000 &&
                       !(reg_status & 0x01u) &&
                       gs_g2h_empty() &&
                       (uint32_t)(s_zxstat_polls - s_bb_rot_polls) >= GS_ROT_MIN_POLLS) {
                s_host_fifo_r = s_host_fifo_w;
                if (gs_hs_idle()) gs_d7_clear_recheck();
                s_bb_rot_us = 0;
            }
        }
    }
    if (s_ngs) ngs_g2h_purge_dead();
    uint8_t v = reg_status | 0x7E;
    // Never mask a reply that is actually queued (belt and braces for the
    // cross-core ordering above: a stuck flag must not hide a byte for ever).
    if (s_host_d7_off && (!s_ngs || gs_g2h_empty())) v &= 0x7F;
    // Real-time pacing for an UNPRODUCTIVE status poll (TheLink tunnel, hw
    // 2026-08-14). core0 emulates a frame in a wall-clock BURST, so a tight
    // `IN A,(#BB) / RLCA / JR NC` wait burns its guest T-state budget in a
    // fraction of the wall time the same loop spends on real hardware — the
    // card gets a far SHORTER wall deadline than a real 20-24 MHz card enjoys.
    // Measured: the tunnel leaves ~5.2k T for the frame handshake; at burst
    // pace that is ~0.1 ms of wall for the card to finish rendering, against
    // ~1.5 ms on a real Pentagon — so a card running at ~21 of 24 MHz missed
    // the INT on ~14% of frames (42 fps, and the music, called once per
    // effect frame, dragged tempo with it — the whole "тормозит TSFM" report;
    // the TSFM probe cleared the player itself: ~19 port accesses/frame,
    // lastT 66.4k, zero frames past 68k).
    //
    // Pacing the poll changes NOTHING the guest can observe — each iteration
    // still costs the same T-states — it only stops wall time from
    // outrunning guest time while the guest is provably doing nothing else.
    // Engages after 48 reads that returned the SAME visible status (a real
    // exchange flips D7/D0 and resets the streak, as does any host write).
    //
    // The pace target is EXACTLY real time: guest T-states elapsed inside the
    // episode, divided by the actual guest clock (3.5 MHz << multiplicator).
    // Not a fixed delay per read — the first cut used 30 µs/read (~3.5x slower
    // than a real 3.5 MHz poll, ~7x slower at 7 MHz) and it regressed
    // TheLink's 16col dragon effect to 40 fps (hw 2026-08-14): that effect's
    // #BB poll waits for a GUEST-side event, so running the guest slower than
    // real wall time stretched its frames to the episode cap. Real-time pacing
    // is the fixed point both callers agree on: a poll that ends on a card
    // event costs exactly the card's true lateness, a poll that ends on a
    // guest event costs exactly what real hardware pays.
    // The 8 ms goal cap bounds a genuinely idle dispatcher poll (NPL's OPROS
    // spins on #BB for seconds) — past it the episode free-runs as before.
    // SD stays pumped inside the wait — the card may block on our mailbox.
    //
    // The episode goal alone double-charged a LATE frame (TheLink's 16col dragon,
    // hw 2026-12-03: core0 19.4 ms of a 20.5 ms frame, IDL -2400, the dragon's
    // two #BB waits a frame still paced to the full guest time of each episode).
    // When the frame's wall clock is already past the guest's position in its
    // window (target - the frame's own overhead, gs_host_frame_behind), the card
    // has had all the wall time the frame can give it: the wait ends there.
    // A guest ahead of its window waits exactly as before.
    if (v == s_bb_pace_last) {
        ++s_bb_pace_streak;
        const uint32_t tsn = *g_gs_host_tstates, sif = *g_gs_host_sif;
        const uint8_t mult = *g_gs_host_mult;
        const bool maxsp = *g_gs_host_maxsp;
        if (s_bb_pace_streak == 48) {              // episode start
            s_bb_pace_t0_us   = time_us_32();
            s_bb_pace_goal_us = 0;
        } else if (!kGsLockstep && s_bb_pace_streak > 48 && !maxsp) {
            uint32_t dt = (tsn >= s_bb_pace_prev_ts)
                            ? tsn - s_bb_pace_prev_ts
                            : tsn + (sif - s_bb_pace_prev_ts);
            if (dt > 2000) dt = 2000;              // not a tight poll — don't credit it
            // µs = T / (3.5 MHz << mult) = T * 2 / (7 << mult)
            s_bb_pace_goal_us += (dt * 2u) / (7u << mult);
            if (s_bb_pace_goal_us > 8000) s_bb_pace_goal_us = 8000;
#if GS_BB_PROBE
            const uint32_t bbp0 = time_us_32();
#endif
            while ((uint32_t)(time_us_32() - s_bb_pace_t0_us) < s_bb_pace_goal_us &&
                   !gs_host_frame_behind(tsn, sif)) {
                gs_host_wait();
                busy_wait_us_32(10);
            }
#if GS_BB_PROBE
            s_bbt_pace_us += time_us_32() - bbp0;
#endif
        }
        s_bb_pace_prev_ts = tsn;
    } else {
        s_bb_pace_last = v;
        s_bb_pace_streak = 0;
    }
    gs_trace_host(TR_BBr, v, reg_status);
#ifdef GS_DEBUG_TRACE
    // Auto-dump on the NPL hang signature: the host polls #BB for ages while
    // D7 stays up and the data FIFO doesn't move — the fw should have drained
    // it within microseconds. One-shot; ~50k polls ≈ a second of spinning.
    {
        static uint32_t s_stuck_polls = 0;
        static uint32_t s_stuck_r = 0;
        static bool     s_stuck_dumped = false;
        if ((reg_status & 0x80u) && s_host_fifo_r != s_host_fifo_w) {
            if (s_host_fifo_r != s_stuck_r) {
                s_stuck_r = s_host_fifo_r;
                s_stuck_polls = 0;
            } else if (++s_stuck_polls == 50000 && !s_stuck_dumped) {
                s_stuck_dumped = true;
                Debug::log("GS: host stuck polling BB with D7 pending — dumping trace");
                s_trace_dump_pending = true;
            }
        } else {
            s_stuck_polls = 0;
        }
    }
#endif
#if GS_BB_PROBE
    s_bbt_calls++;
    s_bbt_us += time_us_32() - bbt0;
#endif
    return v;
}

// Push host byte into the FIFO. Returns immediately while there's room
// (typical case: SCL/MOD bulk loads). Spins only when FIFO is full;
// after a short bound, drops the oldest byte to keep moving — preferable
// to a long stall on core0 or to overwriting reg_data_zx mid-stream
// (which would cascade-corrupt the sample bank).
//
// FIFO size is 512 bytes; at 37500 bytes/sec drain rate that's ~14 ms
// buffer — enough to absorb a full SCL sector (256 B) plus a margin.
// Pacing state for the NeoGS co-scheduling below (core0-only).
static uint32_t s_b3_seen_r   = 0;
static uint32_t s_b3_drain_us = 0;

// The fw dispatcher is up after a card reboot. In FLASH on purpose: the caller lives
// in .ngsovl, whose window has no room for it.
static void __attribute__((noinline)) ngs_fw_ready() {
    if (!s_grst_by_guest) {
        // OUR reboot (F11 / a machine reset) is done: the previous program's port
        // traffic and music are history, and hostActive() must not keep the TS
        // renderer on core0 for them (fishbone ran ~5 s at 38 FPS after borntro12's
        // music, hw 2026-11-30). Taken at the END of the boot so the reset's own DAC
        // step and the boot-gate spin are behind it.
        s_host_last_us = s_out_change_us = time_us_32() - 2u * GS_IDLE_US;
        if (Config::arch == A_TSCONF) VIDEO::tsC1GsForget();
    }
    Debug::log("NGS: fw dispatcher ready");
}

void GS::hostWriteB3(uint8_t data) {
    GS_LK_SYNC();
    GS_PERF(s_perf_h_b3w++);
    // Classic GS: the host READ #B3 since its last write while its own bytes were
    // still unread (s_host_d7_off). On hardware that read dropped data_bit, so the
    // card never saw them announced, and this write overwrites the single
    // data_reg_out — they are gone. Our FIFO kept them: Dune II's gs_probe
    // (8 x OUT #B3 / IN #B3) left eight 0s queued in front of every later
    // argument, the idle classic dispatcher never drains them, and D7 stayed up,
    // so each gs_wdat waited out its 12 s timeout ("GS memory" hang, hw
    // 2026-10-02). Classic only: NeoGS has its own command-boundary collapse and
    // its deep FIFO is load-bearing (FH1/ZP4, see the comment below).
    if (!s_ngs && s_host_d7_off && s_host_fifo_w != s_host_fifo_r)
        s_host_fifo_r = s_host_fifo_w;   // core1 pop racing this ends "empty" too
    s_host_d7_off = 0;   // ZX writes #B3 -> the flag is set (zxbus.v)
    gs_host_touch();
    s_bb_pace_streak = 0;  // host made progress — new poll episode
    gs_trace_host(TR_B3w, data, reg_status);
    // NeoGS co-scheduling: while the card is ACTIVELY draining, wait for the
    // FIFO to empty before pushing the next byte — the interface behaves like
    // the real one-byte latch with flow control instead of byte loss, so fw
    // 1.11's unconditional-read-then-maybe-discard receiver (main_ngs.asm
    // LOADEFWT) and its blind latch peeks meet an EMPTY latch exactly as on
    // hardware, and the pre-command flush/collapse below never see a live
    // stream to destroy (FH1 blasts 14-32 KB blocks with no handshake — the
    // per-byte "wait" on its ZX side is a screen-attribute progress bar).
    // ADAPTIVE: if the consumer has not drained for >15 ms (longer than the
    // fw's longest legitimate mid-stream pause, the ~5-10 ms INT sample
    // refill), push immediately — ZP4's detect pre-fills 200+ bytes nobody
    // reads and pays this wait at most once. Handshaked flows (NPL etc.)
    // find the FIFO empty and never wait at all.
    // Threshold: byte-by-byte protocols (ZP4's module upload writes one #B3
    // byte per command round-trip) keep the backlog at 1-2 and must NEVER
    // wait — with music playing the card pops a byte in ~ms, and waiting for
    // it inside every OUT stalled core0 hard enough to slow the whole
    // emulated ZX ("ZP4 тормозит", hw 2026-08-10). Only a writer running
    // AHEAD of the card (a blast) accumulates 4+, and only blasts need the
    // latch-like pacing.
    if (!kGsLockstep && s_ngs && s_host_fifo_w - s_host_fifo_r >= 4) {
        uint32_t now = time_us_32();
        uint32_t p0 = s_h2c_pops;
        if (p0 != s_b3_seen_r) { s_b3_seen_r = p0; s_b3_drain_us = now; }
        if (now - s_b3_drain_us <= 15000) {
            uint32_t t0 = now;
            while (s_host_fifo_w != s_host_fifo_r) {
                gs_host_wait();         // card may be blocked on the SD mailbox
                __dmb();
                now = time_us_32();
                uint32_t p = s_h2c_pops;
                if (p != s_b3_seen_r) { s_b3_seen_r = p; s_b3_drain_us = now; }
                else if (now - s_b3_drain_us > 15000) break;  // consumer died mid-wait
                if (now - t0 > 30000) break;                  // hard cap, never wedge core0
            }
            hostB3WaitUs += time_us_32() - t0;
            GS_PERF(s_perf_h_spin_us += time_us_32() - t0);
        }
    }
    uint32_t w = s_host_fifo_w;
    uint32_t used = w - s_host_fifo_r;
    if (used >= GS_HOST_FIFO_SIZE) {
        // Wait for room only while the card is actually draining. A guest that
        // writes (and reads) #B3 with no command to the card fills the FIFO and
        // nothing ever pops it: 500 us per OUT froze the emulator (~2500 OUT/s,
        // fifo=512, BB=0 in the PERF log, 2026-10-25). On hardware the write
        // simply overwrites the latch.
        uint32_t spin_t0 = time_us_32();
        uint32_t p0 = s_h2c_pops;
        if (p0 != s_b3_seen_r) { s_b3_seen_r = p0; s_b3_drain_us = spin_t0; }
        const bool draining = !kGsLockstep && (spin_t0 - s_b3_drain_us) <= 15000;
        while (draining && (s_host_fifo_w - s_host_fifo_r) >= GS_HOST_FIFO_SIZE
               && (time_us_32() - spin_t0) < 500) {
            if (gs_host_wait_hook) gs_host_wait_hook();
            __dmb();
        }
        hostB3WaitUs += time_us_32() - spin_t0;
        GS_PERF(s_perf_h_spin_us += time_us_32() - spin_t0);
        (void)spin_t0;
        if ((s_host_fifo_w - s_host_fifo_r) >= GS_HOST_FIFO_SIZE) {
            s_host_fifo_r = s_host_fifo_w - GS_HOST_FIFO_SIZE + 1;
        }
        w = s_host_fifo_w;
    }
    if (s_ngs) {
        // NOT a latch here, deliberately — do not reinstate the collapse.
        //
        // Real hardware's #B3 host->card side IS a single-byte register: a
        // second write overwrites the first. Emulating that literally (dropping
        // the unread byte on every write) is wrong for us, because it copies
        // the register without copying the TIMING that makes it safe. On the
        // card the firmware reads the byte within microseconds, so the host
        // never actually overwrites an unread one; here the GS-Z80 runs on
        // core1 while the ZX only advances while core0 executes a frame, so a
        // host that writes two bytes in a row (a command's two parameters, say)
        // routinely gets the first one thrown away.
        //
        // It was added 2026-08-06 to stop NPL's GET_RZN wedging on a pinned D7,
        // and it did — but it was treating the symptom: the flag was pinned for
        // other reasons, all since fixed. hw 2026-08-07: with the collapse gone
        // BOTH Z-Player 4 (module load, which it had broken outright — the
        // regression bisected to exactly this hunk in 9de338e) and NPL work.
        //
        // Classic GS never had it, which is why "works on GS, hangs on NeoGS"
        // was the tell: the deep FIFO is what FH1GS-style loaders need, and ZP4
        // is one of them.
    }
    s_host_fifo[w & GS_HOST_FIFO_MASK] = data;
    s_h2c_tag = s_g2h_w;   // replies already queued predate this byte
    __dmb();
    s_host_fifo_w = w + 1;
    __dmb();
    hostB3Bytes++;
    gs_status_or(&reg_status, 0x80u);  // D7=1: data byte pending for the card
    gs_hs('P', data, reg_status);
#if NGS_TRACE
    s_hs_last_p = data;
#endif
}

void GS::hostWriteBB(uint8_t data) {
    GS_LK_SYNC();
    GS_PERF(s_perf_h_bbw++);
    gs_host_touch();
    s_bb_pace_streak = 0;  // host made progress — new poll episode
    gs_trace_host(TR_BBw, data, reg_status);
#ifdef GS_DEBUG_TRACE
    // Auto-dump trigger: ZP4 GS-detection sequence starts with CMD 0xD2 →
    // CMD 0x20. Schedule a dump so we can see the full handshake on UART.
    if (data == 0xD2) {
        s_trace_dump_pending = true;
    }
#endif
    // Wait for GS to complete initialization before delivering commands.
    // GS-Z80 runs its C000 init (populates work_ram dispatch table) after
    // the RAM test. Commands arriving before this completes jump into
    // uninitialized work_ram (NOP sled → ROM reboot → D7=1 stuck forever).
    //
    // g_gs_main_loop is set on the second GS OUT(03) (end of C000 init).
    // On real hardware GS is fully booted before ZX software starts; our
    // emulator runs them concurrently so fast loaders can beat GS init.
    // C000 init can take >200 ms at emulated speed; cap at 2 s.
    // NeoGS boots much longer: the loader walks the SD card (FAT parse,
    // NEOGS.ROM lookup — hw log: ~1.3M SPI exchanges) before falling back to
    // the flash GS ROM, ~2 s emulated at turbo-boot with the mailbox pumped.
    // The cap was 5 s "to cover a detect racing a GSCTR (#33) warm reset";
    // since 2026-09-21 that race is settled the hardware way (ngs_warm_reset
    // keeps the command pending) and turbo-boot also runs under a TS-Conf
    // renderer while the host waits, so the spin — which FREEZES the guest,
    // unlike hardware — is bounded at 3 s. It stays at all only as the safety
    // net for OUR F11 deviation (the card reboots on a ZX reset; a title that
    // reaches it within the boot would otherwise lose its first command to
    // INIT's CLRCBIT, exactly as hardware loses one sent during a real boot).
    // ...but NOT when the GUEST reset the card itself (OUT (#33),#80): on hardware
    // the ZX keeps running while the card boots and the command it writes now is
    // the LOADER's to eat (RDBYT01 inside its poll window, RDBYT03's CLRCBIT after
    // it) — TheLink does exactly that, `C_GRST` then command 00 within
    // microseconds, and the spin froze it for 615 ms per boot (hw log
    // 2026-09-21: its tunnel came 1-3 s late). GS Player's `#23` is eaten the
    // same way and its detect still passes: the collapsed latch it reads back is
    // NUMPG (hostWriteCtrl), and the `#6A` it writes during the SD walk survives
    // INIT's CLRCBIT through gsio_clr_cbit's unread-command re-raise and is
    // dispatched by COMINT. The spin stays for OUR resets (F11 / a launch), where
    // the guest has no idea the card is rebooting.
    if (!g_gs_main_loop && !(s_ngs && s_grst_by_guest)) {
        const uint32_t boot_cap_us = s_ngs ? 3000000 : 2000000;
        uint32_t t0 = time_us_32();
        while (!g_gs_main_loop && (time_us_32() - t0) < boot_cap_us) {
#if HOST_BUILD
            gs_lk_run_free();      // lockstep: nothing else runs the card now
#endif
            gs_host_wait();        // NGS: firmware may be inside the SD boot path
            gs_host_touch();       // the spin IS the host waiting: keeps hostActive()
                                   // true, i.e. turbo-boot on under a TS-Conf renderer
                                   // (it would lapse 500 ms into a 2 s boot otherwise)
            __dmb();
        }
        const uint32_t held_ms = (time_us_32() - t0) / 1000u;
        if (!g_gs_main_loop) {
            Debug::log("GS: hostWriteBB timeout waiting for GS boot (cmd %02X held %lu ms)",
                       (unsigned)data, (unsigned long)held_ms);
        } else {
            Debug::log("GS: boot gate held cmd %02X for %lu ms, fw up", (unsigned)data,
                       (unsigned long)held_ms);
        }
    }
    // Flush stale B3 data if the FIFO has an implausibly large backlog.
    // ZPlayer's echo test pre-fills B3 with 200+ bytes before the first CMD;
    // these stale bytes corrupt CMD handlers that read from port 2.
    // Normal protocol puts at most 1-2 data bytes before a CMD.
    // Flush threshold = 16: more than any legitimate pre-CMD data burst.
    // Only clear D7 if the flush actually emptied it (don't clobber a GS
    // response already waiting in reg_data_gs with D7=1 from OUT(03)).
    {
        uint32_t fifo_used = s_host_fifo_w - s_host_fifo_r;
        if (fifo_used > 16) {
            s_host_fifo_r = s_host_fifo_w;
            gs_status_and(&GS::reg_status, ~0x80u);  // D7=0: FIFO now empty
        }
    }
    // NeoGS: #B3 is a single-byte LATCH on real hardware — at a command
    // boundary the firmware can only ever observe the LAST pre-command write.
    // NPL's own detect writes a probe byte before ACK-only commands (0xFF,
    // 0x1F — the fw ACKs without reading data), harmless on a real latch
    // since the next write simply overwrites it. Our FIFO instead QUEUES it,
    // so a later, real data-carrying command (0x10, needing its own 2 bytes)
    // can dequeue that stale orphan first, leaving NPL's actual bytes stuck
    // behind it — NPL then spins on #BB forever waiting for D7 to clear (hw
    // 2026-08-05, CONFIRMED independent of the earlier core1 deadlock and SD
    // mailbox race: reproduces identically with both of those fixed and the
    // SD boot verified reading real VBR/FAT content — the PC sits at the same
    // IN A,(BB)/RLA/JR C address as originally found). Collapse the backlog
    // to the newest byte on every command; F3/F4 (restart interface —
    // nothing may legitimately precede them) drop it entirely. Classic GS
    // keeps the deep FIFO — FH1GS-style loaders outrun the fw's drain with
    // command+data pairs and need the backlog (hw-tested).
    if (s_ngs) {
        s_g2h_r = s_g2h_w;                 // stale reply bytes cannot span commands
        s_card_reply_bit = 0;
        uint32_t r = s_host_fifo_r, w2 = s_host_fifo_w;
        if (data == 0xF3 || data == 0xF4) {
            if (r != w2) s_host_fifo_r = w2;
            gs_status_and(&GS::reg_status, ~0x80u);
        } else if (w2 - r > 1) {
            s_host_fifo_r = w2 - 1;
        }
    }

    // Push into command FIFO (drop-oldest if full — same policy as B3).
    uint32_t w = s_cmd_fifo_w;
    uint32_t used = w - s_cmd_fifo_r;
    if (used >= GS_CMD_FIFO_SIZE) {
        s_cmd_fifo_r = s_cmd_fifo_w - GS_CMD_FIFO_SIZE + 1;
    }
    s_cmd_fifo[w & GS_CMD_FIFO_MASK] = data;
    __dmb();
    s_cmd_fifo_w = w + 1;
    reg_command = data;  // mirror to scalar for any direct-readers
                         // (this scalar is the hardware's command LATCH: what
                         // gsio_in_cmd falls back to once the FIFO is drained)
    // Baseline for the stale-command flush in hostReadBB — the window it
    // measures starts at the command it is judging, not at some earlier one.
    s_cmd_w_reads = s_cmd_reads;
    s_cmd_w_acks  = s_cmd_acks;
    s_cmd_w_polls = s_zxstat_polls;
    gs_hs('C', data, reg_status);

    __dmb();
    gs_status_or(&reg_status, 0x01u);  // D0=1: command available
}

// NeoGS ZX control port #33 (GSCTR). Reset and NMI are latched for core1 —
// s_cpu must never be mutated from core0 while z80_run may be in flight;
// step() consumes the flags between run chunks.
void GS::ngsBootRelease() {
    if (s_ngs_boot_hold) s_ngs_boot_hold = false;
}

bool GS::ngsSnapshot(Snapshot& out) {
    if (!enabled || !s_ngs) return false;
    out.pc  = Z80_PC(s_cpu);  out.sp = Z80_SP(s_cpu);
    out.af  = Z80_AF(s_cpu);  out.bc = Z80_BC(s_cpu);
    out.de  = Z80_DE(s_cpu);  out.hl = Z80_HL(s_cpu);
    out.ix  = Z80_IX(s_cpu);  out.iy = Z80_IY(s_cpu);
    out.cfg0 = s_ngs_cfg0;  out.mpag = s_ngs_mpag;  out.mpagex = s_ngs_mpagex;
    out.status = reg_status; out.intena = s_ngs_intena; out.intreq = s_ngs_intreq;
    out.zxdma = g_ngs_zxdma; out.dma_addr = s_ngs_dma_pos;
    out.clock_hz = clockHz();
    return true;
}

bool GS::ngsCpuPeek(uint16_t addr, uint8_t* dst, uint32_t len) {
    if (!enabled || !s_ngs) return false;
    for (uint32_t i = 0; i < len; i++) {
        uint16_t a = (uint16_t)(addr + i);
        const uint8_t* base = s_fetch_page[a >> 13];
        dst[i] = base ? base[a & 0x1FFF] : 0xFF;
    }
    return true;
}

void GS::hostIfaceFlush() {
    if (!enabled) return;
    s_host_d7_off = 0;
    // Same producer-side flush pattern as hostWriteBB's >16-backlog drain
    // (advancing the read index from core0 races a concurrent core1 pop only
    // benignly — both end at "empty"). A fw parked in WTDTL waiting for a
    // now-flushed byte self-heals: the next command sets D0 and WTDTL's
    // (status & 0x81) abort path returns it to the dispatcher.
    s_host_fifo_r = s_host_fifo_w;
    s_cmd_fifo_r  = s_cmd_fifo_w;
    gs_status_and(&GS::reg_status, ~0x80u);
    gs_status_and(&reg_status, ~0x81u);   // D7 (data pending) + D0 (command)
}

void GS::launchStop() {
    if (!enabled || !neogs || !g_gs_main_loop || s_ngs_grst_pending) return;
    // The fw dispatcher is polling ZXSTAT (PC 0x0270/0x0281, once per card INT
    // period, ~200 us apart even throttled): it will take #F3. A card running
    // uploaded code (TheLink) never reaches those PCs — leave it. Watched here for
    // up to 2 ms: the main loop (and with it any older observation) stood still
    // while the F5 browser was open.
    const uint32_t polls0 = s_fw_idle_polls, t0 = time_us_32();
    bool idle = false;
    while ((uint32_t)(time_us_32() - t0) < 2000u) {
#if HOST_BUILD
        gs_lk_run_free();      // lockstep: nothing else runs the card now
#endif
        if (s_fw_idle_polls != polls0) { idle = true; break; }
    }
    if (!idle) {
        Debug::log("NGS: launch: card not in its fw dispatcher, left running");
        return;
    }
    hostWriteBB(0xF3);
    s_forget_at_us = (time_us_32() + 300000u) | 1u;
    Debug::log("NGS: launch: #F3 sent (stop the previous program's playback)");
}

void GS::ngsReset() {
    if (!enabled || !neogs) return;
    s_grst_by_guest    = false;  // OUR reset (F11 / launch): the guest does not know, so the boot gate spins
    s_ngs_grst_pending = true;   // consumed by step() on core1, like C_GRST
}

// RAM: render_core evaluates this on every loop iteration whenever the TS
// renderer has priority (see main.cpp), i.e. exactly while core1 is busiest.
bool __not_in_flash_func(GS::hostActive)() {
    if (!enabled) return false;
    const uint32_t now = time_us_32();
    return (uint32_t)(now - s_host_last_us)  <= GS_IDLE_US
        || (uint32_t)(now - s_out_change_us) <= GS_IDLE_US;
}

void GS::hostWriteCtrl(uint8_t data) {
    if (!enabled || !neogs) return;
    GS_LK_SYNC();
    gs_host_touch();
    gs_hs('N', data, reg_status);
    gs_host_sd_service();
    if (data & 0x80) {                            // C_GRST — warm reset
        // Latched for core1 (s_cpu is core1's), but the BOOT GATE has to drop
        // NOW, on this core: a host that resets the card and writes its first
        // command ~0.6 ms later (WC's GS Player: `OUT (#33),#80`, 256 reads of
        // #B3, `OUT (#BB),#23`) must find hostWriteBB's spin armed, or the
        // command goes into the FIFO before core1 has even seen the reset, the
        // LOADER then eats it (RDBYT01/RDBYT03 clear D0 without answering) and
        // the player reads a stale latch as the page count — "GS not found"
        // (hw log 2026-09-21: `first ZXDATWR 00` / `fw dispatcher ready` with
        // the card already `unobserved`, no `hostWriteBB timeout`). The setters
        // of g_gs_main_loop check s_ngs_grst_pending so the OLD firmware's
        // idle loop cannot raise it again before core1 consumes the reset.
        s_ngs_grst_pending = true;
        s_grst_by_guest    = true;   // hostWriteBB must NOT spin on this boot, see there
        __dmb();
        g_gs_main_loop = false;
        s_gs_booted    = false;
        // ...and the host's view of the card->host DATA register collapses to
        // its last byte HERE, not in ngs_warm_reset on core1 (which also does
        // it, too late for what follows). Hardware has ONE data_reg_in; our
        // g2h queue keeps every unread reply, and the fw's own boot leaves two
        // in it — INIT's `XOR A / OUT (ZXDATWR)` and its NUMPG write — that its
        // INITVAR-tail `IN (ZXDATRD)` clears only on hardware (our card-side
        // read deliberately does not drop the queue; ZP4 needs it). GS Player
        // then reads #B3 256 times right after its reset expecting one stable
        // value and got 00 then 3E: "GS not found", first command F3 (hw log
        // 2026-09-21, `boot gate held cmd F3 for 662 ms`). Core0 is this
        // queue's consumer (hostReadB3), so advancing r here is race-free.
        { const uint32_t w = s_g2h_w; if (w - s_g2h_r > 1) s_g2h_r = w - 1; }
        Debug::log("NGS: host C_GRST via #33 (%02X) - boot gate dropped", (unsigned)data);
    }
    if (data & 0x40) s_ngs_nmi_pending  = true;   // C_GNMI
    if (data & 0x20) s_ngs_led ^= 1;              // C_GLED — LED toggle
}

int16_t __not_in_flash_func(GS::getSampleLeft)() {
    if (s_ngs) {
        int32_t l, r;
        gs_mix_lr(l, r);
        return (int16_t)l;
    }
    int l = (int)reg_vol[0] * ((int)reg_ch[0] - 128)
          + (int)reg_vol[3] * ((int)reg_ch[3] - 128);
    return (int16_t)l;
}

int16_t __not_in_flash_func(GS::getSampleRight)() {
    if (s_ngs) {
        int32_t l, r;
        gs_mix_lr(l, r);
        return (int16_t)r;
    }
    int r = (int)reg_vol[1] * ((int)reg_ch[1] - 128)
          + (int)reg_vol[2] * ((int)reg_ch[2] - 128);
    return (int16_t)r;
}

// Convert signed int16 DAC mix (roughly ±16000) to unsigned 0..255
// with silence at 128. >>7 fits ±125 into the byte; +128 biases.
static inline uint8_t gs_to_u8(int32_t v) {
    int32_t u = 128 + (v >> 7);
    if (u < 0)   { GS_PERF(s_perf_clip++); return 0; }
    if (u > 255) { GS_PERF(s_perf_clip++); return 255; }
    return (uint8_t)u;
}

// Always inlined: getLiveLR runs from RAM in the audio IRQ on the board.
static inline __attribute__((always_inline)) void gs_out_note(uint8_t L, uint8_t R);

void __not_in_flash_func(GS::getLiveLR)(uint8_t& L, uint8_t& R) {
    if (__atomic_load_n(&s_run_state, __ATOMIC_ACQUIRE) == GS_RUN_RESETTING) {
        L = 128;
        R = 128;
        return;
    }

    // Drain from ring with fractional decimation into the 31250 Hz audio IRQ.
    // The nominal numerator is the producer's 37500 Hz INT rate (1.2 entries
    // per call), but it is TRACKED, not fixed — see the controller below.
    uint32_t w = s_ring_wpos;
    // DMB: ensures we see the ring data that was written before wpos was
    // incremented by the producer on core1 (matched by dmb in step()).
    __dmb();
    uint32_t r = s_ring_rpos;
    uint32_t avail = w - r;

    // Adaptive drain rate. The producer is wall-clock paced but capacity-bound:
    // when core1 can't sustain the emulated GS clock it delivers slightly fewer
    // than 37500 samples/s (hw 2026-08-06, NeoGS @24 MHz on 504 MHz: 23.7 MHz
    // achieved, int=37100/37500). With a fixed 6:5 ratio that 1.3% deficit
    // drains the ring to empty ~180×/s and every one of those repeats the
    // previous sample — a continuous crackle. Nudging the numerator toward
    // whatever the producer actually sustains converts the deficit into an
    // equally small tempo offset, which is inaudible. Bound at ±3% so a real
    // failure (producer far behind, e.g. 24 MHz asked of a 378 MHz build)
    // degrades to plain underruns instead of an audible pitch slide — that
    // case wants a lower NeoGS clock, not resampling.
    //
    // Proportional only: the residual error is what parks the ring just below
    // the target, which is exactly where we want it. Averaged over a 256-call
    // (~8 ms) window because avail jitters by ±2 entries call to call.
    // Frozen while idle-throttled: the producer is deliberately starving the
    // ring then, and adapting to that would resume playback 3% slow.
    if (w != 0 && !s_idle_throttled) {
        s_depth_acc += avail;
        if (++s_depth_cnt >= GS_DEPTH_WINDOW) {
            int32_t mean = (int32_t)(s_depth_acc / GS_DEPTH_WINDOW);
            s_depth_acc = 0;
            s_depth_cnt = 0;
            int32_t rate = (int32_t)GS_INT_HZ
                         + (mean - (int32_t)s_ring_target) * GS_DRAIN_GAIN;
            if (rate < (int32_t)GS_DRAIN_MIN) rate = (int32_t)GS_DRAIN_MIN;
            if (rate > (int32_t)GS_DRAIN_MAX) rate = (int32_t)GS_DRAIN_MAX;
            s_drain_rate = (uint32_t)rate;
        }
    }

    if (avail == 0) {
        // Ring empty — hold last value (silence at startup).
        if (w == 0) { L = 128; R = 128; return; }
        // Producer starvation: the same sample is emitted again. Counted
        // separately from `part` below because a full repeat is the audible
        // one (zipper/crackle), while a short drain only shifts the average.
        GS_PERF(if (!s_idle_throttled) s_perf_ring_und++);   // expected while throttled
        uint32_t last = (w - 1) & GS_RING_MASK;
        L = gs_to_u8(s_ring_L[last]);
        R = gs_to_u8(s_ring_R[last]);
        return;
    }
#if GS_PERF_TRACE
    if (avail < s_perf_ring_min) s_perf_ring_min = avail;
    if (avail > s_perf_ring_max) s_perf_ring_max = avail;
#endif

    s_drain_frac += s_drain_rate;           // ≈37500, tracked
    uint32_t n = s_drain_frac / 31250u;
    s_drain_frac %= 31250u;
    if (n == 0) n = 1;
    if (n > avail) { n = avail; GS_PERF(s_perf_ring_part++); }

    int32_t sumL = 0, sumR = 0;
    for (uint32_t i = 0; i < n; i++) {
        sumL += s_ring_L[(r + i) & GS_RING_MASK];
        sumR += s_ring_R[(r + i) & GS_RING_MASK];
    }
    L = gs_to_u8(sumL / (int32_t)n);
    R = gs_to_u8(sumR / (int32_t)n);
    s_ring_rpos = r + n;
    gs_out_note(L, R);
}

// The LED and the idle-throttle input for one output sample (getLiveLR, and the
// host's drainFrame).
static inline __attribute__((always_inline)) void gs_out_note(uint8_t L, uint8_t R) {
    // Light on CHANGING output, not on a non-zero level. The channel latches
    // keep whatever the firmware last wrote, so a card sitting idle after (or
    // before) playback usually holds a non-silent DC value and `sumL || sumR`
    // stayed true forever — the GS indicator was lit solid while the card was
    // only scanning its SD card (hw 2026-08-07). A DC offset is not sound.
    static uint8_t s_led_prevL = 0, s_led_prevR = 0;
    if (L != s_led_prevL || R != s_led_prevR) {
        s_led_prevL = L; s_led_prevR = R;
        LED::touchR(LED::GS);               // the indicator stays 1-LSB sensitive
    }
    // Idle-throttle input, per channel so a fixed stereo imbalance cannot look
    // like signal for ever (see GS_PP_WINDOW_US).
    {
        static uint8_t  s_ppL_lo = 255, s_ppL_hi = 0, s_ppR_lo = 255, s_ppR_hi = 0;
        static uint32_t s_pp_t0 = 0;
        if (L < s_ppL_lo) s_ppL_lo = L;
        if (L > s_ppL_hi) s_ppL_hi = L;
        if (R < s_ppR_lo) s_ppR_lo = R;
        if (R > s_ppR_hi) s_ppR_hi = R;
        const uint32_t now = time_us_32();
        if ((uint32_t)(now - s_pp_t0) >= GS_PP_WINDOW_US) {
            if ((uint8_t)(s_ppL_hi - s_ppL_lo) > GS_PP_DEADBAND ||
                (uint8_t)(s_ppR_hi - s_ppR_lo) > GS_PP_DEADBAND)
                s_out_change_us = now;
            s_ppL_lo = s_ppR_lo = 255; s_ppL_hi = s_ppR_hi = 0; s_pp_t0 = now;
        }
    }
}

#if HOST_BUILD
// Host: one frame of GS output for the frame's ZX samples. The card runs in
// lockstep with the guest (pumpGuest), so a frame's worth of ring entries
// (~768 at 37500 Hz for a 20.48 ms Pentagon frame) arrives in one burst, and the
// board's drain servo - a 128-entry cushion averaged over 256 calls, made for a
// producer that never stops - read that burst as a deep ring, pinned the rate at
// +3% and emptied the ring every frame: repeated samples, audible as distortion.
// Here everything the card produced up to the frame's end is spread over the
// frame's `n` output samples (box average), so GS keeps the guest's tempo exactly
// and travels with the AY mix through one ring. Output: gs_to_u8() - 128.
void GS::drainFrame(int16_t* L, int16_t* R, int n) {
    if (n <= 0) return;
    if (__atomic_load_n(&s_run_state, __ATOMIC_ACQUIRE) == GS_RUN_RESETTING) {
        for (int i = 0; i < n; i++) L[i] = R[i] = 0;
        return;
    }
    pumpGuest();                                  // the card up to the frame's end
    const uint32_t w = s_ring_wpos;
    uint32_t r = s_ring_rpos;
    uint32_t avail = w - r;
    // A frame not drained (max speed, a skipped mix): keep at most two frames'
    // worth, or the next frame would play them all at double speed.
    const uint32_t cap = (uint32_t)n * 12 / 5;
    if (avail > cap) { r = w - cap; avail = cap; }
    if (avail == 0) {
        uint8_t l = 128, rr = 128;
        if (w) { l = gs_to_u8(s_ring_L[(w - 1) & GS_RING_MASK]); rr = gs_to_u8(s_ring_R[(w - 1) & GS_RING_MASK]); }
        GS_PERF(s_perf_ring_und++);
        for (int i = 0; i < n; i++) { L[i] = (int16_t)l - 128; R[i] = (int16_t)rr - 128; }
        gs_out_note(l, rr);
        return;
    }
    for (int i = 0; i < n; i++) {
        uint32_t a = (uint32_t)((uint64_t)avail * i / n);
        uint32_t b = (uint32_t)((uint64_t)avail * (i + 1) / n);
        int32_t sL = 0, sR = 0;
        if (b <= a) {                             // fewer entries than samples: hold
            sL = s_ring_L[(r + a) & GS_RING_MASK];
            sR = s_ring_R[(r + a) & GS_RING_MASK];
            b = a + 1;
        } else {
            for (uint32_t k = a; k < b; k++) {
                sL += s_ring_L[(r + k) & GS_RING_MASK];
                sR += s_ring_R[(r + k) & GS_RING_MASK];
            }
        }
        const uint8_t l = gs_to_u8(sL / (int32_t)(b - a));
        const uint8_t rr = gs_to_u8(sR / (int32_t)(b - a));
        L[i] = (int16_t)l - 128;
        R[i] = (int16_t)rr - 128;
        if ((i & 63) == 0) gs_out_note(l, rr);
    }
    s_ring_rpos = r + avail;
}
#endif

// =================================================================
// traceDump — flush the ring buffer to Debug::log
// =================================================================
// Walks entries in chronological order (oldest first). Time is rendered
// relative to the first emitted entry so values are short and easy to
// eyeball. Each line is one event:
//
//   GS@   123 KIND   data=DD st=SS  ZX=PPPP  GS=PPPP
//
// Buffer is cleared after dump so the next event window starts fresh.
// Caller (pollPerf, OSD entry, etc.) decides when to invoke. When trace is
// compiled out (GS_DEBUG_TRACE not defined), this is a no-op stub.
#ifdef GS_DEBUG_TRACE
void GS::traceDump() {
    uint32_t end = s_trace_pos;
    if (end == 0) {
        Debug::log("GS trace: empty");
        return;
    }
    uint32_t total = (end > GS_TRACE_SIZE) ? GS_TRACE_SIZE : end;
    uint32_t start = end - total;  // oldest entry index (mod GS_TRACE_SIZE)

    Debug::log("GS trace: %u entries (pos=%u)", (unsigned)total, (unsigned)end);
    uint32_t base_us = s_trace[start & GS_TRACE_MASK].us;
    for (uint32_t i = 0; i < total; i++) {
        const GsTraceEntry& e = s_trace[(start + i) & GS_TRACE_MASK];
        uint32_t rel = e.us - base_us;
        if (e.pad > 0) {
            Debug::log("GS@%7u %s data=%02X st=%02X ZX=%04X GS=%04X x%u",
                       (unsigned)rel,
                       gs_trace_kind_name(e.kind),
                       (unsigned)e.data, (unsigned)e.st,
                       (unsigned)e.pc_zx, (unsigned)e.pc_gs,
                       (unsigned)(e.pad + 1));
        } else {
            Debug::log("GS@%7u %s data=%02X st=%02X ZX=%04X GS=%04X",
                       (unsigned)rel,
                       gs_trace_kind_name(e.kind),
                       (unsigned)e.data, (unsigned)e.st,
                       (unsigned)e.pc_zx, (unsigned)e.pc_gs);
        }
    }
    Debug::log("GS trace: end");
    s_trace_pos = 0;
    for (int i = 0; i < 16; i++) s_trace_last_idx[i] = 0;
}
#else
void GS::traceDump() {
    Debug::log("GS trace: disabled (build with -DGS_DEBUG_TRACE)");
}
#endif

// Hex + ASCII dump of GS work-RAM (CPU 0x4000-0x7FFF). 16 bytes per line:
//   GSwr 5B00 00 00 00 .. 00 |.................|
// Skips runs of identical lines, printing "* (NNN bytes same)" as in `xxd`.
void GS::dumpWorkRam(uint16_t start, uint16_t len) {
    if (start < 0x4000 || start >= 0x8000) {
        Debug::log("GS dumpWorkRam: bad start %04X", (unsigned)start);
        return;
    }
    uint32_t end = (uint32_t)start + len;
    if (end > 0x8000) end = 0x8000;
    Debug::log("GS work_ram dump: %04X..%04X", (unsigned)start, (unsigned)(end - 1));

    char asc[17];
    asc[16] = 0;
    uint8_t prev_line[16];
    bool have_prev = false;
    bool in_run   = false;
    uint32_t run_bytes = 0;
    for (uint32_t addr = start; addr < end; addr += 16) {
        const uint8_t* row = &s_gs_work_ram[addr - 0x4000];
        if (have_prev && memcmp(prev_line, row, 16) == 0) {
            if (!in_run) in_run = true;
            run_bytes += 16;
            continue;
        }
        if (in_run) {
            Debug::log("GSwr   * (%u bytes same)", (unsigned)run_bytes);
            in_run = false;
            run_bytes = 0;
        }
        for (int i = 0; i < 16; i++) {
            uint8_t b = row[i];
            asc[i] = (b >= 0x20 && b < 0x7F) ? (char)b : '.';
        }
        Debug::log("GSwr %04X %02X %02X %02X %02X %02X %02X %02X %02X "
                   "%02X %02X %02X %02X %02X %02X %02X %02X |%s|",
                   (unsigned)addr,
                   row[0], row[1], row[2], row[3],
                   row[4], row[5], row[6], row[7],
                   row[8], row[9], row[10], row[11],
                   row[12], row[13], row[14], row[15],
                   asc);
        memcpy(prev_line, row, 16);
        have_prev = true;
    }
    if (in_run) {
        Debug::log("GSwr   * (%u bytes same)", (unsigned)run_bytes);
    }
    Debug::log("GS work_ram dump: end");
}


uint16_t gs_dbg_gs_pc(void) { return (uint16_t)Z80_PC(s_cpu); }

// =================================================================
// .pss snapshot (src/speccy/core/Pss.cpp)
// =================================================================
// PSGS = the card: GS-Z80 registers, host interface (latches + the three FIFOs'
// unread bytes), INT phase, boot flags and, for NeoGS, the register file, ZX-DMA
// window and the decoder's SCI registers. Card RAM follows as 16 KB chunks in
// card-physical numbering — PSGP {off u32, 16 KB} or PSGF {off u32, byte} for a
// uniform one. The card is frozen under the run lock for the whole save / load,
// so core1 never runs on half a state. Not saved: the MP3 decoder's stream (the
// player feeds it again) and the output rings. The SD-card SPI state machine (NgsSd)
// goes in its own PSNS block.
#include "speccy/core/PssIo.h"
#include "app/TryAlloc.h"
#include <stdlib.h>

static constexpr uint8_t  GS_SNAP_VER = 1;
static constexpr uint32_t GS_SNAP_CHUNK = 0x4000;
// In the GS window's tail (claimed only while GS is on): every reader tests
// GS::enabled first.
static GS_OVL_BSS bool     s_snap_ok;     // a PSGS matching this card was applied
static GS_OVL_BSS uint32_t s_snap_size;   // its RAM size (card-physical bytes)

// Card RAM in card-physical numbering: classic = s_gs_ram's offsets (the work
// RAM on SPI PSRAM is a separate buffer standing in for offset 0x8000), NeoGS =
// the 64 KB low part then s_gs_ram.
static uint32_t gs_snap_ram_total() { return s_ngs ? s_ngs_ram_total : GS::gs_ram_size; }
static uint8_t* gs_snap_ptr(uint32_t off) {
    // NeoGS: GS_SNAP_CHUNK-aligned chunks never straddle a 16 KB page, so the SRAM
    // page cache's copy (when the page is hot) is the whole chunk.
    if (s_ngs) {
        if (s_gs_use_spi && off >= NGS_LOW_RAM_SIZE) return nullptr;
        return ngs_ram_ptr(off);
    }
    if (off == GS_WORK_RAM_OFF && s_gs_use_spi) return s_gs_work_ram;
    return s_gs_use_spi ? nullptr : s_gs_ram + off;
}

// A byte cursor: the fixed part of PSGS is built in a stack buffer and written in
// one go — a W::u8 per field inlines an f_write each and cost ~9 KB of flash.
namespace {
struct SnapBuf {
    uint8_t* p; uint32_t n = 0, cap;
    SnapBuf(uint8_t* b, uint32_t c) : p(b), cap(c) {}
    __attribute__((noinline)) void b8(uint8_t v)   { if (n < cap) p[n] = v; n++; }
    __attribute__((noinline)) void b16(uint16_t v) { b8((uint8_t)v); b8((uint8_t)(v >> 8)); }
    __attribute__((noinline)) void b32(uint32_t v) { b16((uint16_t)v); b16((uint16_t)(v >> 16)); }
    __attribute__((noinline)) uint8_t g8()   { return n < cap ? p[n++] : (n++, 0); }
    __attribute__((noinline)) uint16_t g16() { uint16_t v = g8(); return (uint16_t)(v | (g8() << 8)); }
    __attribute__((noinline)) uint32_t g32() { uint32_t v = g16(); return v | ((uint32_t)g16() << 16); }
};
}
static constexpr uint32_t GS_SNAP_FIXED = 75, GS_SNAP_NGS = 64;

// The unread bytes of one FIFO: u16 count, then the bytes (at most two raw runs).
static void snapPutFifo(Pss::W& w, const volatile uint8_t* buf, uint32_t mask, uint32_t r, uint32_t wp) {
    uint32_t n = wp - r;
    if (n > mask + 1) n = mask + 1;
    w.u16((uint16_t)n);
    const uint32_t at = r & mask, first = (mask + 1 - at) < n ? (mask + 1 - at) : n;
    w.raw((const void*)(buf + at), first);
    w.raw((const void*)buf, n - first);
}

bool GS::snapSave(Pss::W& w) {
    if (!enabled) return true;
    gs_begin_reset();
    uint8_t fx[GS_SNAP_FIXED + GS_SNAP_NGS];
    SnapBuf o(fx, sizeof(fx));
    o.b8(GS_SNAP_VER);
    o.b8(s_ngs ? 2 : 1);
    o.b32(gs_snap_ram_total());
    // GS-Z80
    o.b16(Z80_PC(s_cpu)); o.b16(Z80_SP(s_cpu)); o.b16(Z80_IX(s_cpu)); o.b16(Z80_IY(s_cpu));
    o.b16(Z80_MEMPTR(s_cpu));
    o.b16(s_cpu.af.uint16_value); o.b16(s_cpu.af_.uint16_value);
    o.b16(s_cpu.bc.uint16_value); o.b16(s_cpu.bc_.uint16_value);
    o.b16(s_cpu.de.uint16_value); o.b16(s_cpu.de_.uint16_value);
    o.b16(s_cpu.hl.uint16_value); o.b16(s_cpu.hl_.uint16_value);
    o.b16(Z80_XY(s_cpu));
    o.b8(s_cpu.r); o.b8(s_cpu.i); o.b8(s_cpu.r7); o.b8(s_cpu.im); o.b8(s_cpu.request);
    o.b8(s_cpu.resume); o.b8(s_cpu.iff1); o.b8(s_cpu.iff2); o.b8(s_cpu.q);
    o.b8(s_cpu.int_line); o.b8(s_cpu.halt_line);
    o.b32(s_cpu.data.uint32_value);
    // Host interface
    o.b8(reg_command); o.b8(reg_data_zx); o.b8(reg_data_gs); o.b8(reg_status); o.b8(reg_page);
    for (int i = 0; i < 8; i++) o.b8(reg_vol[i]);
    for (int i = 0; i < 8; i++) o.b8(reg_ch[i]);
    o.b8((uint8_t)((s_card_reply_bit ? 1 : 0) | (s_host_d7_off ? 2 : 0) | (s_int_pending ? 4 : 0) |
                   (s_gs_booted ? 8 : 0) | (g_gs_main_loop ? 16 : 0) | (s_ngs_boot_hold ? 32 : 0)));
    o.b32(s_int_timer_ts);
    // NeoGS
    if (s_ngs) {
        o.b8(s_ngs_cfg0); o.b8(s_ngs_mpag); o.b8(s_ngs_pg2_b0); o.b8(s_ngs_mpagex);
        o.b8(s_ngs_intena); o.b8(s_ngs_intreq); o.b8(s_ngs_tim_frq); o.b8(s_ngs_sctrl);
        o.b8(s_ngs_led);
        for (int i = 0; i < 4; i++) o.b8(s_ngs_win[i]);
        o.b8(s_ngs_dma_mod); o.b8(s_ngs_dma_cst); o.b32(s_ngs_dma_pos); o.b8(s_ngs_dma_pre);
        o.b32(s_ngs_int_cnt);
        o.b8((uint8_t)((s_ngs_nmi_pending ? 1 : 0) | (s_ngs_grst_pending ? 2 : 0) | (s_grst_by_guest ? 4 : 0)));
        for (int i = 0; i < 16; i++) o.b16(s_mp3_reg[i]);
        o.b8(s_mp3_sci[0]); o.b8(s_mp3_sci[1]); o.b8((uint8_t)s_mp3_sci_idx);
        o.b32(s_mp3_md_bytes);
    }
    w.begin("PSGS");
    w.raw(fx, o.n);
    snapPutFifo(w, s_host_fifo, GS_HOST_FIFO_MASK, s_host_fifo_r, s_host_fifo_w);
    snapPutFifo(w, s_cmd_fifo,  GS_CMD_FIFO_MASK,  s_cmd_fifo_r,  s_cmd_fifo_w);
    snapPutFifo(w, s_g2h_buf,   GS_G2H_MASK,       s_g2h_r,       s_g2h_w);
    w.end();
    if (s_ngs) {   // PSNS: the card's SD interface, mid-sector if it was streaming
        uint8_t* sd = (uint8_t*)tryMalloc(NgsSd::SNAP_MAX);
        if (sd) {
            const uint32_t n = NgsSd::snapSave(sd);
            w.begin("PSNS"); w.raw(sd, n); w.end();
            free(sd);
        }
    }

    // RAM, 16 KB at a time. SPI PSRAM is read twice through a small bounce (once
    // for the uniform test, once to write), so no 16 KB buffer is needed.
    const uint32_t total = gs_snap_ram_total();
    for (uint32_t off = 0; off < total && w.ok; off += GS_SNAP_CHUNK) {
        const uint8_t* p = gs_snap_ptr(off);
        uint8_t b[512];
        uint8_t v;
        bool uniform = true;
        if (p) {
            v = p[0];
            for (uint32_t k = 1; k < GS_SNAP_CHUNK && uniform; k++) uniform = p[k] == v;
        } else {
            psram_read_range(s_gs_ram_base + off, b, 1);
            v = b[0];
            for (uint32_t k = 0; k < GS_SNAP_CHUNK && uniform; k += sizeof(b)) {
                psram_read_range(s_gs_ram_base + off + k, b, sizeof(b));
                for (uint32_t j = 0; j < sizeof(b); j++) if (b[j] != v) { uniform = false; break; }
            }
        }
        if (uniform) { w.begin("PSGF"); w.u32(off); w.u8(v); w.end(); continue; }
        w.begin("PSGP"); w.u32(off);
        if (p) w.raw(p, GS_SNAP_CHUNK);
        else for (uint32_t k = 0; k < GS_SNAP_CHUNK && w.ok; k += sizeof(b)) {
            psram_read_range(s_gs_ram_base + off + k, b, sizeof(b));
            w.raw(b, sizeof(b));
        }
        w.end();
    }
    s_pump_last_us = 0;   // do not catch up the time the save took
    gs_end_reset();
    return w.ok;
}

void GS::snapLoadBegin() {
    if (!enabled) return;
    s_snap_ok = false;
    gs_begin_reset();
    gs_reset_state();
}

static bool snapGetFifo(Pss::R& r, uint32_t& left, volatile uint8_t* buf, uint32_t mask,
                        volatile uint32_t& rp, volatile uint32_t& wp) {
    if (left < 2) return false;
    const uint32_t n = r.u16(); left -= 2;
    if (n > mask + 1 || n > left) return false;
    r.raw((void*)buf, n);
    left -= n;
    rp = 0; wp = n;
    return true;
}

void GS::snapLoadState(Pss::R& r, uint32_t size) {
    if (!enabled || size < GS_SNAP_FIXED) return;
    uint8_t fx[GS_SNAP_FIXED + GS_SNAP_NGS];
    const uint32_t fixed = GS_SNAP_FIXED + (s_ngs ? GS_SNAP_NGS : 0);
    const uint32_t take = size < fixed ? size : fixed;
    r.raw(fx, take);
    SnapBuf in(fx, take);
    if (in.g8() < 1) return;
    const uint8_t mode = in.g8();
    s_snap_size = in.g32();
    // A card of another kind, or more RAM than this one has: the state does not
    // fit, the card is reset at the end instead (owner's rule 4).
    if (mode != (s_ngs ? 2 : 1) || s_snap_size > gs_snap_ram_total() ||
        (s_snap_size & (GS_SNAP_CHUNK - 1)) || take < fixed) {
        Debug::log("[PSS] GS: %s card, %u KB in the file vs %s %u KB here - resetting the card",
                   mode == 2 ? "NeoGS" : "GS", (unsigned)(s_snap_size >> 10),
                   s_ngs ? "NeoGS" : "GS", (unsigned)(gs_snap_ram_total() >> 10));
        return;
    }
    Z80_PC(s_cpu) = in.g16(); Z80_SP(s_cpu) = in.g16(); Z80_IX(s_cpu) = in.g16(); Z80_IY(s_cpu) = in.g16();
    Z80_MEMPTR(s_cpu) = in.g16();
    s_cpu.af.uint16_value = in.g16(); s_cpu.af_.uint16_value = in.g16();
    s_cpu.bc.uint16_value = in.g16(); s_cpu.bc_.uint16_value = in.g16();
    s_cpu.de.uint16_value = in.g16(); s_cpu.de_.uint16_value = in.g16();
    s_cpu.hl.uint16_value = in.g16(); s_cpu.hl_.uint16_value = in.g16();
    Z80_XY(s_cpu) = in.g16();
    s_cpu.r = in.g8(); s_cpu.i = in.g8(); s_cpu.r7 = in.g8(); s_cpu.im = in.g8(); s_cpu.request = in.g8();
    s_cpu.resume = in.g8(); s_cpu.iff1 = in.g8(); s_cpu.iff2 = in.g8(); s_cpu.q = in.g8();
    s_cpu.int_line = in.g8(); s_cpu.halt_line = in.g8();
    s_cpu.data.uint32_value = in.g32();
    reg_command = in.g8(); reg_data_zx = in.g8(); reg_data_gs = in.g8(); reg_status = in.g8(); reg_page = in.g8();
    for (int i = 0; i < 8; i++) reg_vol[i] = in.g8();
    for (int i = 0; i < 8; i++) reg_ch[i] = in.g8();
    const uint8_t fl = in.g8();
    s_card_reply_bit = (fl & 1) ? 1 : 0;
    s_host_d7_off    = (fl & 2) ? 1 : 0;
    s_int_pending    = (fl & 4) != 0;
    s_gs_booted      = (fl & 8) != 0;
    g_gs_main_loop   = (fl & 16) != 0;
    s_ngs_boot_hold  = (fl & 32) != 0;
    s_int_timer_ts = in.g32();
    if (s_ngs) {
        s_ngs_cfg0 = in.g8(); s_ngs_mpag = in.g8(); s_ngs_pg2_b0 = in.g8(); s_ngs_mpagex = in.g8();
        s_ngs_intena = in.g8(); s_ngs_intreq = in.g8(); s_ngs_tim_frq = in.g8() & 7; s_ngs_sctrl = in.g8();
        s_ngs_led = in.g8();
        for (int i = 0; i < 4; i++) s_ngs_win[i] = in.g8();
        s_ngs_dma_mod = in.g8(); s_ngs_dma_cst = in.g8(); s_ngs_dma_pos = in.g32(); s_ngs_dma_pre = in.g8();
        s_ngs_int_cnt = in.g32();
        const uint8_t nf = in.g8();
        s_ngs_nmi_pending  = (nf & 1) != 0;
        s_ngs_grst_pending = (nf & 2) != 0;
        s_grst_by_guest    = (nf & 4) != 0;
        for (int i = 0; i < 16; i++) s_mp3_reg[i] = in.g16();
        s_mp3_sci[0] = in.g8(); s_mp3_sci[1] = in.g8(); s_mp3_sci_idx = in.g8();
        s_mp3_md_bytes = in.g32();
    }
    uint32_t left = size - fixed;
    if (!snapGetFifo(r, left, s_host_fifo, GS_HOST_FIFO_MASK, s_host_fifo_r, s_host_fifo_w) ||
        !snapGetFifo(r, left, s_cmd_fifo,  GS_CMD_FIFO_MASK,  s_cmd_fifo_r,  s_cmd_fifo_w)  ||
        !snapGetFifo(r, left, s_g2h_buf,   GS_G2H_MASK,       s_g2h_r,       s_g2h_w)) return;
    s_h2c_tag = s_g2h_w; s_g2h_dead = 0;
    s_snap_ok = r.ok && in.n == fixed;
}

void GS::snapLoadPage(Pss::R& r, const char id[4], uint32_t size) {
    if (!enabled || !s_snap_ok) return;
    const bool fill = Pss::idIs(id, "PSGF");
    if (fill ? size < 5 : size != 4 + GS_SNAP_CHUNK) return;
    const uint32_t off = r.u32();
    if (off >= s_snap_size || (off & (GS_SNAP_CHUNK - 1))) return;
    uint8_t* p = gs_snap_ptr(off);
    if (fill) {
        const uint8_t v = r.u8();
        if (p) memset(p, v, GS_SNAP_CHUNK);
        else {
            uint8_t b[256];
            memset(b, v, sizeof(b));
            for (uint32_t k = 0; k < GS_SNAP_CHUNK; k += sizeof(b))
                psram_write_range(s_gs_ram_base + off + k, b, sizeof(b));
        }
    } else if (p) {
        r.raw(p, GS_SNAP_CHUNK);
    } else {
        uint8_t b[512];
        for (uint32_t k = 0; k < GS_SNAP_CHUNK && r.ok; k += sizeof(b)) {
            r.raw(b, sizeof(b));
            psram_write_range(s_gs_ram_base + off + k, b, sizeof(b));
        }
    }
}

void GS::snapLoadEnd(const uint8_t* sd, uint32_t sdLen) {
    if (!enabled) return;
    if (s_snap_ok) {
        // Everything the registers imply.
        if (s_ngs) {
            static const uint16_t div_tab[8] = {1, 2, 4, 8, 16, 64, 256, 1024};
            s_ngs_int_div = div_tab[s_ngs_tim_frq];
            s_dac_mask = (s_ngs_cfg0 & 0x04) ? 7 : 3;
            ngs_apply_clock();
            ngs_rebuild_map();
            ngs_zxdma_gate();
            NgsSd::reset();
            if (sd && sdLen) NgsSd::snapLoad(sd, sdLen);
            NgsMp3::reset();
        } else {
            setClock();
        }
        s_pump_last_us = 0;
        s_host_last_us = time_us_32();   // not "unobserved" the moment it resumes
        gs_end_reset();
        Debug::log("[PSS] GS: card state restored (%u KB)", (unsigned)(s_snap_size >> 10));
        return;
    }
    gs_end_reset();
    // No usable state: the card starts over, like after a .sna.
    if (s_ngs) ngsReset(); else reset();
}
