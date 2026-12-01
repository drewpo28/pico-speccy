#ifndef CODEOVERLAY_H
#define CODEOVERLAY_H

#include <cstddef>
#include <cstdint>

// Code overlays — SRAM that only an OPTIONAL subsystem ever executes.
//
// Two families of hot code here are SRAM-resident and useless to most sessions:
// the TS-Conf whole-line renderer + #nnAF port/DMA/INT path (~14.7 KB) and the
// General Sound / NeoGS card — the GS-Z80 redcode core, its memory callbacks,
// the SD and MP3 paths (~25 KB). Their addresses are fixed by the linker, so a
// plain 48K session with no GS pays all ~40 KB for code it can never call, and
// code cannot be allocated at runtime.
//
// So each family gets a WINDOW at a fixed VMA under the core0 stack (.tsovl and
// .gsovl, rp2350-memmap.ld) whose LOAD image sits in flash like any .data
// section but is NOT copied by crt0. CodeOverlay::apply() copies the windows
// this boot actually needs; the rest are handed to the heap by raising the
// ceiling our own _sbrk() enforces.
//
// THE HEAP IS A LIST OF REGIONS (since 2026-09-14). There is one upward-growing
// sbrk cursor, but our _sbrk (CodeOverlay.cpp) JUMPS over a resident window into
// the released windows above it when a request no longer fits below — newlib's
// dlmalloc was built for a non-contiguous MORECORE (it fences the old top and
// frees it). So every released window reaches the heap whatever is resident:
// Layout, heap at the bottom: [heap ...][.ftovl][.tsovl][.dmaovl][.ngsovl][.gsovl][stack]
// (.ftovl = TS-Conf VDAC2, 2026-10-01: never resident without .tsovl.)
// (.ngsovl = the NeoGS-only half of GS, 2026-09-30: never resident without .gsovl,
// so it never splits a run of released windows).
//   nothing on             -> one region, heap gains all three
//   GS on, TS+DMA off      -> one region, heap gains .tsovl + .dmaovl
//   TS on, GS off          -> two regions: base + [.dmaovl .gsovl] (32 KB)
//   TS on, GS on           -> two regions: base + [.dmaovl]
// A stranded region loses its last <4 KB to dlmalloc's page rounding, so the
// order still matters a little: windows most often released TOGETHER should be
// adjacent (one region, one rounding loss), which .dmaovl/.gsovl are. A window
// whose feature is ON is never given back — only a boot decision (or a
// mid-session claim, below) settles that.
//
// No relocation is involved and no PIC: the VMA is fixed, so the linker resolved
// every branch and literal for exactly the address we copy to. This is the same
// mechanism .scratch_y already uses (AT > FLASH), only with the copy deferred to
// us instead of crt0.
//
// The invariant that makes it safe: the ceiling starts LOW (window reserved,
// i.e. today's behaviour) and is only ever RAISED. A firmware that dies before
// apply() therefore behaves exactly as it does with the overlay compiled out,
// and raising a ceiling can never invalidate an allocation that already exists.
//
// The rule for putting anything in here: it must be UNREACHABLE on every other
// machine. A call into an unloaded window is a jump into heap data, which is the
// worst failure class in this firmware. Every entry point below is behind a gate
// that is false on other machines — Z80Ops::isTsconf, ts_render_live,
// g_ts_c1_live, g_tsconf_wr, or the a8 == 0xAF port decode — and that is the
// thing to re-verify before adding a function, not just that it "looks TS-only".

// ZX Next code outside NextVideo/NextInt/NextPorts (CPU::nextFrameLoop): the
// .nxovl window collects this named section too (cmake/memory-layout.cmake).
#if defined(NEXT_CODE_OVERLAY) && NEXT_CODE_OVERLAY
#define NX_OVL_CODE __attribute__((noinline, section(".nxovl_code")))
#else
#define NX_OVL_CODE __attribute__((noinline)) __not_in_flash("next")
#endif
// eLeMeNt ZX: Z80::exec_nocheck_elm and its fallbacks (Z80_JLS.cpp), the FastDMA run
// (Element.cpp) and the chunky run writer (ElmHgfx.cpp). Its window (.elmovl) aliases
// the SRAM of the static ZX pages 5/7 (RAM_128K), which an eLeMeNt boot re-binds to
// butter; the heap and the HGFX SRAM arena are untouched (rp2350-memmap.ld).
#if defined(ELM_CODE_OVERLAY) && ELM_CODE_OVERLAY
#define ELM_OVL_CODE __attribute__((noinline, section(".elmovl_code")))
#else
#define ELM_OVL_CODE __attribute__((noinline)) __not_in_flash("elm")
#endif

// Classic ZX renderers (Video.cpp: MainScreen and its twins, the border walkers,
// Update_Border_* incl. DS80 / Gigascreen, the Gigascreen prev-FB window): the .zxovl
// window between .data and .bss. Loaded on every boot except the ZX Next's, where
// the range holds framebuffer rows instead (~19 KB less FB on the heap). The rule: UNREACHABLE on a
// Next session - the Next renders through NextVideo whatever its personality (host
// gcov 2026-12-01: none of them runs), and leaving the Next always reboots
// (MachineSwitch, Config::requestMachine). Not noinline: the bodies keep the
// inlining they had in .data.
#if defined(ZX_CODE_OVERLAY) && ZX_CODE_OVERLAY
#define ZX_OVL_CODE __attribute__((section(".zxovl")))
#else
#define ZX_OVL_CODE __not_in_flash("video")
#endif

#if !defined(TSCONF_CODE_OVERLAY)
#define TSCONF_CODE_OVERLAY 0
#endif

#if TSCONF_CODE_OVERLAY
// One named section cannot hold both code and read-only data (GCC: "causes a
// section type conflict"), hence the pair — same split TS_RENDER_HOT/_RO
// already had.
#define TS_OVL_CODE __attribute__((section(".tsovl")))
#define TS_OVL_RO   __attribute__((section(".tsovl_ro")))
// Zero-initialised DATA only TS-Conf touches (the ts256 palette-bank tables,
// read per pixel by core1 — SRAM at a fixed VMA like the code, so unlike a
// palloc block it cannot land in PSRAM). No load image: .tsovl_bss is NOLOAD
// and CodeOverlay zeroes it whenever the window is claimed. Same rule as the
// code — every access must sit behind a TS-only gate (ts_pal256_live).
#define TS_OVL_BSS  __attribute__((section(".tsovl_bss")))
// Initialised mutable data (the DRAM-cache rows' 0xFF fill, the row->page maps,
// the hit/inv row pointers): rides in the LOADED part of the window, so a claim
// re-initialises it from flash instead of needing an init function. Costs its
// own size in flash, unlike TS_OVL_BSS.
#define TS_OVL_DATA __attribute__((section(".tsovl_data")))
#else
#define TS_OVL_CODE __not_in_flash("tsconf")
#define TS_OVL_RO   __not_in_flash("tsconf_ro")
#define TS_OVL_BSS
#define TS_OVL_DATA
#endif

#if !defined(VDAC2_CODE_OVERLAY)
#define VDAC2_CODE_OVERLAY 0
#endif
#if VDAC2_CODE_OVERLAY
// TS-Conf VDAC2 (FT812) hot code: the .ftovl window, loaded only on a boot that
// comes up as TS-Conf with Config::tsconf_vdac2 on — the one condition under which
// Ft812::init runs — heap on every other boot. Anything here must be reachable only
// through the initialised chip (Ft812's own entry points, ft_live, the video sink).
// Code and read-only tables need separate names (section type conflict).
#define FT_OVL_CODE __attribute__((section(".ftovl")))
#define FT_OVL_RO   __attribute__((section(".ftovl_ro")))
#else
#define FT_OVL_CODE
#define FT_OVL_RO
#endif

#if GS_CODE_OVERLAY
// Zero-initialised GS DATA in the tail of the GS window (.gsovl_bss, NOLOAD,
// zeroed by CodeOverlay when the window is loaded): heap on every session with
// General Sound off. Only arrays whose EVERY accessor runs behind GS::enabled /
// GS::neogs / s_ngs, i.e. only when apply() has loaded the window — never a
// variable read by code outside src/speccy/devices/gs/ (GS::enabled, g_ngs_zxdma, the reg_*).
#define GS_OVL_BSS   __attribute__((section(".gsovl_bss")))
// NeoGS-only code and data: the .ngsovl window, loaded only when the boot comes
// up with Config::gs_enabled == 2, heap otherwise (classic GS included). Code
// here must be reachable only through s_ngs / GS::neogs / g_ngs_zxdma.
// NgsSd.cpp and NgsMp3.cpp are collected by object file, like .gsovl.
#define NGS_OVL_CODE __attribute__((section(".ngsovl")))
#define NGS_OVL_BSS  __attribute__((section(".ngsovl_bss")))
#else
#define GS_OVL_BSS
#define NGS_OVL_CODE __not_in_flash("ngs")
#define NGS_OVL_BSS
#endif
// The GS family needs NO source annotation for its CODE: its whole directory (src/speccy/devices/gs/) is
// GS-only, so rp2350-memmap.ld collects .gsovl BY OBJECT FILE — the pattern
// Z80_CORE_IN_RAM already uses — and the same objects are excluded from .data's
// .time_critical sweep. That is deliberately not a macro: per-function marks
// can be forgotten, an object-file rule cannot.

namespace CodeOverlay {

// Boot decision, called from ESPectrum::setup() in the window between
// Config::load() and the first heap consumer. tsconf = "the machine this boot
// comes up on is TS-Conf"; gs = "Config::gs_enabled is not Off" — the SAME
// condition that gates the single GS::init() call site, which is why the GS
// window needs no runtime claim: Audio > General Sound is AC_REBOOT, so a guest
// can never bring the card up on a session that released its window.
// next = "this boot may come up as the ZX Next" (the Next renderer window).
// dma = "something can reach the Z80 DMA register file" (Config::dma_mode, an
// MB-02+, or the Next's zxnDMA); dmaClassic = "the CLASSIC byte loop can run",
// which is dma minus the Next — see the two windows in rp2350-memmap.ld.
// elm = "this boot comes up as the eLeMeNt ZX" (its Z80 loop window, .elmovl).
// zx = "the classic ZX renderers may run": false only on a boot that is certain to come
// up as the ZX Next (ESPectrum::setup), which gives their window to malloc.
void apply(bool tsconf, bool gs, bool dma, bool dmaClassic, bool ngs, bool vdac2, bool next, bool elm, bool zx);

// The classic renderers' window (.zxovl) is loaded. Once a Next boot has given it away, it
// cannot come back without a reboot: a path that leaves the Next without one calls
// forceZxNextBoot() and reboots (the next apply() then loads it whatever the arch).
bool zxResident();
// The released window as a framebuffer donor (ESPectrum donateZxPagesToFb, Next only):
// its bytes, 0 when it is resident or compiled out. It sits in SRAM bank group 0-3
// next to the RAM code, so it goes to the FB rows (already in that group: the
// pages0123/46 donors), never to malloc, where the Next's hot state would land in it.
size_t zxSpare(uint8_t** p);
void forceZxNextBoot();
// Consumed by setup before apply(): true once after forceZxNextBoot() + reboot.
bool zxForcedThisBoot();

// Enabling a feature OUTSIDE that window: load its overlay if the window is
// still untouched (the heap grows upward and rarely reaches the top tens of KB,
// so this normally succeeds), false if the heap has already grown into it.
// TS-Conf's caller then reboots (requestMachine already has that shape).
// The Z80 DMA is REBOOT-CLASS since 2026-10-17 (SET_DMA in UiStage.h), so its
// windows are loaded by apply() at boot; what still calls claimForDma() live is
// MB-02+ (MB02::init, which runs its own transfer through the same engine) and
// the boot backstop in ESPectrum::setup, and a refusal leaves the feature off.
bool claimForTsconf();
bool claimForDma();
// Only the DMA REGISTER window (.dmarovl): what a Next boot runs. claimForDma()
// adds the classic byte loop's window on top of it, for the DMA card / MB-02+.
bool claimDmaRegs();
bool claimForNext();
// The eLeMeNt window is loaded (Video.cpp gates the eLeMeNt loop on it).
bool elmResident();
// The heap regions again (setup: COMPLETE), for a UART capture that missed the boot.
void logHeapRegions();

// Diagnostics for Hardware/Memory Info: window size, bytes used by the content,
// and whether the window is currently code (true) or heap (false).
enum Which { WIN_TS = 0, WIN_DMA, WIN_DMAL, WIN_GS, WIN_NGS, WIN_FT, WIN_NX };
unsigned windowBytes(Which w);
// Do two windows share any address (both non-empty)? .dmaovl lives inside .ftovl.
bool     windowsOverlap(Which a, Which b);
unsigned contentBytes(Which w);
bool     loaded(Which w);

} // namespace CodeOverlay

#endif // CODEOVERLAY_H
