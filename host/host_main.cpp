// pico-speccy on a PC: the SDL2 front end.
//
// Threads, mirroring the RP2350:
//   core0  - ESPectrum::setup() then ESPectrum::loop() (never returns), as main() does;
//   core1  - the render_core pumps (TS-Conf / VDAC2 / Next line renderers, GS::pump);
//   vsync  - calls ESPectrum_vsync() at the machine's frame rate, or the monitor's
//            with V-Sync on (absolute schedule; the window never paces the machine);
//   main   - SDL: window, events, presenting VIDEO::vga.frameBuffer.
// Keyboard: SDL scancodes are USB HID usage ids, so key events are turned into HID
// boot reports and fed to the firmware's own process_kbd_report() (extracted from
// src/main.cpp at configure time) on core0.
#include <SDL.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <string>
#include <cstdlib>
#include "speccy/machines/Element/ElmHgfx.h"
#include "host_posix.h"

#include "pico_host.h"
#include "host_video.h"
#include "host_menu.h"
#include "host_hid.h"
#include "app/input/PadBits.h"
#include "app/ESPectrum.h"
#include "app/Config.h"
#include "speccy/z80/z80.h"
#include "speccy/core/MemESP.h"
#include "net/HttpsGet.h"
#include "speccy/video/Video.h"
#include "speccy/video/Declash.h"
#include "speccy/video/Remaster.h"
#include "speccy/devices/gs/GS.h"
#include "speccy/devices/storage/IDE.h"
#include "speccy/core/MemESP.h"

extern "C" {
#include "drivers/graphics/graphics.h"
void ESPectrum_vsync(void);
void host_sd_flush(void);   // host_disk.cpp
void host_fatfs_flush_all(void);   // host_fatfs.cpp
#ifdef HOST_COVERAGE
void __gcov_dump(void);     // a --coverage twin: _exit() below skips the atexit dump
#endif
void ts_render_core1_pump(void);
bool ts_render_core1_prio(void);
bool ts_render_core1_busy(void);
extern volatile bool g_ts_c1_live;
extern volatile bool g_ft_c1_live;
void ft812_render_core1_pump(void);
void next_render_core1_pump(void);
extern volatile bool g_next_c1_live;
}

void process_kbd_report(hid_keyboard_report_t const* report, hid_keyboard_report_t const* prev);
void host_pads_event(const SDL_Event& e);   // host_pad.cpp
void host_pads_sample();
void host_pads_apply();
uint32_t host_presented = 0;   // presented-frame count: PICOSPECCY_KEYS / _PAD timing
void repeat_handler(void);

extern const char* host_sd_path;
extern std::string host_root;
extern std::string host_root2;
extern char** host_argv;

input_bits_t gamepad1_bits = {};
input_bits_t gamepad2_bits = {};


// ---- keyboard: SDL thread builds reports, core0 consumes them ------------------------
static std::mutex s_kmx;
static std::vector<hid_keyboard_report_t> s_reports;
static hid_keyboard_report_t s_cur = {}, s_prev = {};

// The PC's mouse as the machine's, while it is grabbed (Ctrl+Alt+M): what mouse_apply()
// does on the board (src/drivers/usbhost/hid_app.cpp, not built here). dx / dy are
// counts, right / down positive; wheel in notches, up positive.
static void mouse_event(bool bl, bool br, bool bm, int dx, int dy, int wheel) {
    static int32_t fracX = 0, fracY = 0;
    static int autoSwap = -1;   // Swap buttons = Auto: the first button pressed alone is left
    ESPectrum::mouseSeen = true;
    if (Config::mouse_swap == 2 && autoSwap < 0 && bl != br) autoSwap = bl ? 1 : 0;
    if (Config::mouse_swap == 1 || (Config::mouse_swap == 2 && autoSwap == 1)) std::swap(bl, br);
    ESPectrum::mouseButtonL = bl;
    ESPectrum::mouseButtonR = br;
    ESPectrum::mouseButtonM = bm;
    fracX += dx * (int32_t)Config::mouse_sens;   // Q8, the remainder is kept
    fracY += dy * (int32_t)Config::mouse_sens;
    const int32_t sx = fracX >> 8, sy = fracY >> 8;
    fracX -= sx << 8;
    fracY -= sy << 8;
    ESPectrum::mouseX += sx;
    ESPectrum::mouseY -= sy;
    ESPectrum::mouseWheel += (uint8_t)wheel;
    ESPectrum::mouseDX += dx;
    ESPectrum::mouseDY += dy;
}
// A grabbed mouse's event; false = not one (or the mouse is the desktop's).
static bool mouse_sdl_event(const SDL_Event& e) {
    static bool bl = false, br = false, bm = false;
    if (!host_mousegrab_on()) {
        if (bl || br || bm) { bl = br = bm = false; mouse_event(false, false, false, 0, 0, 0); }
        return false;
    }
    switch (e.type) {
    case SDL_MOUSEMOTION: mouse_event(bl, br, bm, e.motion.xrel, e.motion.yrel, 0); return true;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: {
        const bool d = e.type == SDL_MOUSEBUTTONDOWN;
        if (e.button.button == SDL_BUTTON_LEFT) bl = d;
        else if (e.button.button == SDL_BUTTON_RIGHT) br = d;
        else if (e.button.button == SDL_BUTTON_MIDDLE) bm = d;
        mouse_event(bl, br, bm, 0, 0, 0);
        return true;
    }
    case SDL_MOUSEWHEEL: mouse_event(bl, br, bm, 0, 0, e.wheel.y); return true;
    default: return false;
    }
}

static void key_event(SDL_Scancode sc, bool down) {
    uint8_t bit = 0;
    switch (sc) {
    case SDL_SCANCODE_LCTRL:  bit = KEYBOARD_MODIFIER_LEFTCTRL; break;
    case SDL_SCANCODE_LSHIFT: bit = KEYBOARD_MODIFIER_LEFTSHIFT; break;
    case SDL_SCANCODE_LALT:   bit = KEYBOARD_MODIFIER_LEFTALT; break;
    case SDL_SCANCODE_LGUI:   bit = KEYBOARD_MODIFIER_LEFTGUI; break;
    case SDL_SCANCODE_RCTRL:  bit = KEYBOARD_MODIFIER_RIGHTCTRL; break;
    case SDL_SCANCODE_RSHIFT: bit = KEYBOARD_MODIFIER_RIGHTSHIFT; break;
    case SDL_SCANCODE_RALT:   bit = KEYBOARD_MODIFIER_RIGHTALT; break;
    case SDL_SCANCODE_RGUI:   bit = KEYBOARD_MODIFIER_RIGHTGUI; break;
    default: break;
    }
    if (bit) {
        if (down) s_cur.modifier |= bit; else s_cur.modifier &= ~bit;
    } else {
        if (sc <= 0 || sc > 0xFF) return;
        const uint8_t kc = (uint8_t)sc;
        if (down) {
            for (uint8_t k : s_cur.keycode) if (k == kc) return;
            for (uint8_t& k : s_cur.keycode) if (!k) { k = kc; break; }
        } else {
            for (uint8_t& k : s_cur.keycode) if (k == kc) k = 0;
        }
    }
    std::lock_guard<std::mutex> lk(s_kmx);
    s_reports.push_back(s_cur);
}

// Called by the emulator (keyboard.cpp, the menus, the reset probe) on core0.
void repeat_me_for_input() {
    std::vector<hid_keyboard_report_t> q;
    {
        std::lock_guard<std::mutex> lk(s_kmx);
        q.swap(s_reports);
    }
    for (const auto& r : q) {
        process_kbd_report(&r, &s_prev);
        s_prev = r;
    }
    host_pads_apply();
    repeat_handler();   // keeps its own deadline (ESPectrum.cpp), as on the firmware
}

// ---- threads ------------------------------------------------------------------------
static std::atomic<bool> s_quit{false};

volatile uint64_t host_gs_busy_us = 0;   // core1 time inside GS::pump that ran the GS-Z80

#if !defined(_WIN32)
static clockid_t s_c0clk = CLOCK_THREAD_CPUTIME_ID, s_c1clk = CLOCK_THREAD_CPUTIME_ID;   // pclog c0/c1
static bool s_c1clkSet = false;
static uint64_t thread_us(clockid_t c) { timespec t; clock_gettime(c, &t); return (uint64_t)t.tv_sec * 1000000u + t.tv_nsec / 1000; }
#endif
// The reboot inside the process (host_reboot.cpp).
extern "C" {
extern volatile int host_reboot_req;
int host_reboot_mark(void);
void host_reboot_apply(void);
void host_park_point(void);
const char* host_reboot_root(void);
void host_reboot_set_root(const char* dir);
}
void host_audio_close(void);   // host_audio.cpp
void host_butter_clear();      // host_stubs.cpp
// The renderer's textures kept in function statics: the reboot frees them.
static SDL_Texture** s_ovRef = nullptr;
static SDL_Texture** s_upRef = nullptr;

static void core1_loop() {
    host_cpuid = 1;
#if !defined(_WIN32)
    pthread_getcpuclockid(pthread_self(), &s_c1clk);
    s_c1clkSet = true;
#endif
    while (!s_quit) {
        host_park_point();
        bool idle = true;
        if (g_ts_c1_live) { ts_render_core1_pump(); idle = false; }
        if (g_ft_c1_live) { ft812_render_core1_pump(); idle = false; }
        if (g_elm_c1_live) { Hgfx::core1Pump(); idle = false; }
        if (g_next_c1_live) { next_render_core1_pump(); idle = false; }
        // GS::pump is NOT called here: the host runs the card on the emulator
        // thread in lockstep with the guest's clock (GS::pumpGuest, GS.cpp).
        // 1 ms, not 0.2: an idle core1 was 5000 wake-ups a second for nothing,
        // more CPU than the emulator itself on the start screen (2026-10-26).
        if (idle) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

namespace NextInt { extern uint32_t g_host_acks, g_host_ackpc[1024]; }   // NextInt.cpp (HOST_BUILD)
static void core0_main() {
    host_cpuid = 0;
#if !defined(_WIN32)
    pthread_getcpuclockid(pthread_self(), &s_c0clk);
#endif
    // PICOSPECCY_EP_LAUNCH=/EP/GAME.COM (a card path): the Enterprise .COM launch
    // as it resumes after a machine-switch reboot (Ep::launchResume reads
    // /tmp/ep_launch.txt under the watchdog tag) — the typed LOAD without a browser.
    if (const char* lp = getenv("PICOSPECCY_EP_LAUNCH")) {
        const std::string dir = host_root + "/tmp";
        (void)mkdir(dir.c_str(), 0777);
        if (FILE* f = fopen((dir + "/ep_launch.txt").c_str(), "wb")) {
            fputs(lp, f); fputs("\n1", f); fclose(f);
            host_watchdog_hw.scratch[1] = 0x45504C4Eu;   // Ep's LAUNCH_TAG
        }
    }
    ESPectrum::setup();
    // Video > Remaster from the config; PICOSPECCY_REMASTER=0/1/2/3 overrides it (bench;
    // 3 = the board's Tones, in the emulator, not in present()).
    host_set_remaster(Config::host_remaster);
    if (const char* rm = getenv("PICOSPECCY_REMASTER")) {
        const uint8_t m = (uint8_t)atoi(rm);
        host_set_remaster(m <= 2 ? m : 0);
        Remaster::setMode((uint8_t)((Config::pictureFx() & ~1) | (m == 3 ? 1 : 0)));
    }
    // PICOSPECCY_FX=mask: the board's picture filters, 1 Tones | 2 De-dither | 4 TV soft (bench).
    if (const char* fx = getenv("PICOSPECCY_FX")) Remaster::setMode((uint8_t)(atoi(fx) & 7));
    // PICOSPECCY_DECLASH=0/1 overrides Video > Clash fix (bench).
    if (const char* dc = getenv("PICOSPECCY_DECLASH")) Declash::setWanted(atoi(dc) != 0);
    // After setup(): the card scan runs here for seconds without blocking, and
    // the frame loop may too (a 28 MHz Next, a disk load) - a high ordinary
    // priority, never realtime (host_rt.cpp).
    host_thread_high_priority("emulator", -15);
    std::thread(core1_loop).detach();
#if ZIFI_NET_CLIENT
    // PICOSPECCY_NETTEST=https://host/path runs the firmware's own HTTPS self-test
    // (DNS, TCP, TLS, HTTP) once at start - a network check without the menu.
    if (const char* u = getenv("PICOSPECCY_NETTEST"))
        fprintf(stderr, "host: net self-test %s: %s\n", u, HttpsGet::selfTest(u) ? "OK" : "FAILED");
#endif
    ESPectrum::loop();
}

// The emulated machine's frame period (ESPectrum::target, e.g. 20480 us on Pentagon):
// on a PC the "display" runs at the machine's own rate, so V-Sync pacing is exact.
static double frame_us() {
    const int64_t t = ESPectrum::target;
    return (t >= 5000 && t <= 50000) ? (double)t : 20000.0;
}

// Ticks the frame loop has not taken yet. ESPectrum::v_sync is a flag, so two
// ticks that arrive while the emulator is late (an OS scheduling hiccup, 40-80 ms
// on a laptop) merged into one and emulated time fell behind for good: the audio
// ring lost that much and the next big pull by the audio server ran it dry
// (2026-10-26, "late frame 83 ms ... underrun"). Counted, the loop runs the missed
// frames back to back. Capped, so a long stop (menu, pause) does not fast-forward.
static std::atomic<int> s_vsync_pending{0};
// ~100 ms (1 would be the old merging behaviour: smoother after a stall, but the
// audio loses the stall).
static constexpr int s_vsync_catchup_max = 5;
// Ticks dropped because the frame loop was already 5 behind: emulated time (and
// its audio) lost for good. Reported every 5 s.
static volatile uint32_t host_vsync_dropped = 0;
// Snapshots taken so far (host_frame_done, below): 0 until the frame loop runs.
static std::atomic<uint32_t> s_snapSeq{0}, s_snapMs{0};


extern "C" bool host_vsync_take(void) {
    int p = s_vsync_pending.load(std::memory_order_acquire);
    while (p > 0) {
        if (s_vsync_pending.compare_exchange_weak(p, p - 1, std::memory_order_acq_rel)) return true;
    }
    return false;
}

// The frame loop waits for a tick on this, woken by vsync_tick(): one wake-up per
// tick instead of a 0.2 ms polling sleep (5000 wake-ups a second, each a trip
// through the laptop's scheduler - and the thing that came back 5-75 ms late).
static std::mutex s_tickMx;
static std::condition_variable s_tickCv;

// A real sleep of up to `us` that ends early when a V-Sync tick arrives.
extern "C" void host_idle_us(uint32_t us) {
    std::unique_lock<std::mutex> lk(s_tickMx);
    s_tickCv.wait_for(lk, std::chrono::microseconds(us),
                      [] { return s_vsync_pending.load(std::memory_order_acquire) > 0 || s_quit; });
}

// One frame tick, from the timer thread below: at the machine's own rate (V-Sync
// off) or at the monitor's (V-Sync on). The window is NOT in this path any more:
// it used to tick after each SDL_RenderPresent, and under Xwayland/GNOME a present
// now and then comes back 2-6 refreshes late - the machine stood still with it
// ("late frame ... wait 40-107 ms, ticks pending 0", 2026-10-26). Now a late
// present only repeats a frame on screen.
static void vsync_tick() {
    int p = s_vsync_pending.load(std::memory_order_relaxed);
    while (p < s_vsync_catchup_max &&
           !s_vsync_pending.compare_exchange_weak(p, p + 1, std::memory_order_acq_rel)) {}
    // Emulated time lost - once the frame loop runs: before its first frame (the
    // card scan in setup()) the ticks pile up by design and mean nothing.
    if (p >= s_vsync_catchup_max && s_snapSeq.load(std::memory_order_relaxed)) host_vsync_dropped++;
    ESPectrum_vsync();
    host_frames++;
    { std::lock_guard<std::mutex> lk(s_tickMx); }   // no lost wake-up against the wait's test
    s_tickCv.notify_all();
}

// The monitor's refresh, Hz: SDL's figure at start, then measured from the window's
// presents while V-Sync drives the machine. Read by the menu's V-Sync description.
static std::atomic<double> s_display_hz{60.0};
static double s_display_hz_sdl = 60.0;   // what SDL reports: bounds the measurement
extern "C" unsigned host_display_hz(void) { return (unsigned)(s_display_hz.load() + 0.5); }

static void vsync_loop() {
    host_thread_realtime("V-Sync tick", 12);
    using clk = std::chrono::steady_clock;
    auto next = clk::now();
    while (!s_quit) {
        host_park_point();
        // V-Sync on: the monitor's rate, so every emulated frame is shown for one
        // refresh (a 50 Hz machine runs ~20% fast on 60 Hz, as on the board with
        // a 60 Hz video mode); the audio follows that pace.
        const bool vs = Config::v_sync_enabled;
        const double period = vs ? 1e6 / s_display_hz.load() : frame_us();
        host_audio_set_speed(vs ? period > 0 ? frame_us() / period : 1.0 : 1.0);
        next += std::chrono::nanoseconds((long long)(period * 1000.0));
        std::this_thread::sleep_until(next);
        if (clk::now() - next > std::chrono::milliseconds(100)) next = clk::now();
        vsync_tick();
    }
}

// ---- presentation ---------------------------------------------------------------------

// CRT screen shape for the CRT filter (host only): the picture is drawn as a mesh whose
// vertices follow a tube's bulge, then a mask - rounded corners plus a soft darkening
// towards the edges - goes over it through the same mesh, so the corners round the
// curved outline. The GPU does the warping; nothing per pixel on the CPU.
static constexpr int CRT_GX = 48, CRT_GY = 36;
static constexpr float CRT_BULGE = 0.045f;   // edge midpoints stay put, corners pull in
// Black with alpha over the undistorted picture rectangle, drawn through the curved
// mesh: rounded corners, darkening towards the edges, and the CRT filter's mask and
// scanlines as smooth profiles locked to the source pixels (the same depths as the
// HDMI driver: hdmi_crt_mask, and a scanline per framebuffer row).
static SDL_Texture* crtOverlay(SDL_Renderer* ren, int W, int H, uint8_t scan, uint8_t crt, int xres, int yres) {
    static SDL_Texture* ov = nullptr;
    s_ovRef = &ov;
    static int key[6] = {-1, -1, -1, -1, -1, -1};
    const int k2[6] = {W, H, scan, crt, xres, yres};
    if (ov && !memcmp(key, k2, sizeof(key))) return ov;
    memcpy(key, k2, sizeof(key));
    if (ov) { SDL_DestroyTexture(ov); ov = nullptr; }
    if (W <= 0 || H <= 0 || xres <= 0 || yres <= 0) return nullptr;
    static const float kScanDepth[5] = {0.0f, 0.75f, 0.60f, 0.45f, 0.30f};
    static const uint16_t kLo[7] = {256, 200, 159, 115, 171, 148, 128};
    const float pi2 = 6.2831853f;
    const float colDepth = 1.0f - kLo[crt <= 6 ? crt : 0] / 256.0f;
    const float colPitch = crt >= 4 ? 1.0f : 2.0f;     // framebuffer pixels per mask period
    const float rowDepth = kScanDepth[scan <= 4 ? scan : 0];
    std::vector<float> colB(W), rowB(H);
    for (int x = 0; x < W; x++) {
        const float ph = (x + 0.5f) / W * xres / colPitch;
        colB[x] = 1.0f - colDepth * (0.5f - 0.5f * std::cos(pi2 * ph));
    }
    for (int y = 0; y < H; y++) {
        const float ph = (y + 0.5f) / H * yres;
        rowB[y] = 1.0f - rowDepth * (0.5f - 0.5f * std::cos(pi2 * ph));
    }
    std::vector<uint32_t> px((size_t)W * H);
    const float R = H * 0.045f;                         // corner radius
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            const float fx = x + 0.5f, fy = y + 0.5f;
            const float qx = std::fabs(fx - W / 2.0f) - (W / 2.0f - R);
            const float qy = std::fabs(fy - H / 2.0f) - (H / 2.0f - R);
            const float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
            const float d = std::sqrt(ox * ox + oy * oy) + std::fmin(std::fmax(qx, qy), 0.0f) - R;
            float inside = 0.5f - d;                    // ~1 px anti-aliased edge
            inside = inside < 0 ? 0 : inside > 1 ? 1 : inside;
            const float u = fx / W, v = fy / H;
            float vig = 16.0f * u * v * (1 - u) * (1 - v);
            vig = 0.62f + 0.38f * std::pow(vig, 0.35f);
            const float a = 1.0f - inside * vig * colB[x] * rowB[y];
            px[(size_t)y * W + x] = (uint32_t)(a * 255.0f + 0.5f) << 24;   // black, alpha a
        }
    }
    ov = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, W, H);
    if (!ov) return nullptr;
    SDL_UpdateTexture(ov, nullptr, px.data(), W * 4);
    SDL_SetTextureBlendMode(ov, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(ov, SDL_ScaleModeLinear);
    return ov;
}

static bool crtScreen(SDL_Renderer* ren, SDL_Texture* src, const SDL_Rect& dst,
                      uint8_t scan, uint8_t crt, int xres, int yres) {
#if SDL_VERSION_ATLEAST(2, 0, 18)
    static std::vector<SDL_Vertex> vtx;
    static std::vector<int> idx;
    static SDL_Rect last = {0, 0, 0, 0};
    if (vtx.empty() || memcmp(&last, &dst, sizeof(dst)) != 0) {
        last = dst;
        vtx.resize((CRT_GX + 1) * (CRT_GY + 1));
        const float cx = dst.x + dst.w / 2.0f, cy = dst.y + dst.h / 2.0f;
        for (int j = 0; j <= CRT_GY; j++) {
            for (int i = 0; i <= CRT_GX; i++) {
                const float u = (float)i / CRT_GX, v = (float)j / CRT_GY;
                const float px = 2 * u - 1, py = 2 * v - 1;
                const float f = (1 - CRT_BULGE * (px * px + py * py)) / (1 - CRT_BULGE);
                SDL_Vertex& e = vtx[j * (CRT_GX + 1) + i];
                e.position.x = cx + px * f * dst.w / 2.0f;
                e.position.y = cy + py * f * dst.h / 2.0f;
                e.color = {255, 255, 255, 255};
                e.tex_coord.x = u;
                e.tex_coord.y = v;
            }
        }
        idx.clear();
        for (int j = 0; j < CRT_GY; j++) {
            for (int i = 0; i < CRT_GX; i++) {
                const int a = j * (CRT_GX + 1) + i, b = a + 1, c = a + CRT_GX + 1, d = c + 1;
                idx.insert(idx.end(), {a, b, c, b, d, c});
            }
        }
    }
    if (SDL_RenderGeometry(ren, src, vtx.data(), (int)vtx.size(), idx.data(), (int)idx.size()) != 0)
        return false;
    if (SDL_Texture* m = crtOverlay(ren, dst.w, dst.h, scan, crt, xres, yres))
        SDL_RenderGeometry(ren, m, vtx.data(), (int)vtx.size(), idx.data(), (int)idx.size());
    return true;
#else
    (void)ren; (void)src; (void)dst; (void)scan; (void)crt; (void)xres; (void)yres;
    return false;
#endif
}
// The last COMPLETE frame, copied by the emulator thread at the frame boundary
// (host_frame_done, top of ESPectrum::loop, before the next frame is drawn).
// present() used to read the live framebuffer whenever a V-Sync tick came - the
// very moment the tick woke the emulator to draw over it - so the window showed a
// mix of two frames, worse when a late frame was made up by several in a row.
static std::mutex s_snapMx;
static std::vector<uint8_t> s_snap;
static int s_snapW = 0, s_snapH = 0;
// The palette that belongs to that frame. present() used to read the live tables, so a
// machine that changes the palette with every picture (eLeMeNt HRXC video, WOWDEMO)
// showed the last complete frame through the NEXT frame's colours now and then
// ("the palette blinks", owner 2026-11-14).
static uint32_t s_snapPal[256], s_snapPair[256][2];
static bool s_snapPairMode = false;
// Row palette at snapshot time (host_lpal_*): table, base, slot owners.
static bool s_snapLpal = false;
static std::vector<uint16_t> s_snapLpRows;
static std::vector<uint8_t> s_snapLpCnt;
static uint32_t s_snapLpBase[16];
static uint16_t s_snapLpOwner[256];
// The window waits for a new snapshot on this (one wake-up per frame, not a 1 ms poll).
static std::mutex s_snapCvMx;
static std::condition_variable s_snapCv;

extern "C" void host_frame_done(void) {
    // PICOSPECCY_APPLYPAL=N: VIDEO::applyPalette() at emulated frame N, from this (the
    // emulation) thread - what a palette change in the menu or the eLeMeNt leaving its
    // extra video does. Bench check for the Gigascreen blends surviving it (2026-11-24).
    if (const char* ap = getenv("PICOSPECCY_APPLYPAL")) {
        static uint32_t frames = 0;
        if (++frames == (uint32_t)atoi(ap)) { VIDEO::applyPalette(); fprintf(stderr, "host: applyPalette at frame %u\n", frames); }
    }
    // PICOSPECCY_FXAT="frame:mask,...": the picture filters switched at emulated frames, as
    // the menu does it (Remaster.h masks: 1 Tones | 2 De-dither | 4 TV soft, 0 = off).
    if (const char* fa = getenv("PICOSPECCY_FXAT")) {
        static uint32_t frames = 0;
        frames++;
        for (const char* p = fa; p && *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : nullptr) {
            unsigned at = 0, mask = 0;
            if (sscanf(p, "%u:%u", &at, &mask) == 2 && at == frames) {
                Remaster::setMode((uint8_t)(mask & 7));
                fprintf(stderr, "host: picture filters %u at frame %u\n", mask & 7, frames);
            }
        }
    }
    uint8_t** fb = VIDEO::vga.frameBuffer;
    const int xres = VIDEO::vga.xres, yres = VIDEO::vga.yres;
    if (!fb || xres <= 0 || yres <= 0) return;
    {
        std::lock_guard<std::mutex> lk(s_snapMx);
        s_snap.resize((size_t)xres * yres);
        for (int y = 0; y < yres; y++) {
            if (fb[y]) memcpy(&s_snap[(size_t)y * xres], fb[y], (size_t)xres);
            else memset(&s_snap[(size_t)y * xres], 0, (size_t)xres);
        }
        s_snapW = xres; s_snapH = yres;
        memcpy(s_snapPal, host_palette, sizeof s_snapPal);
        memcpy(s_snapPair, host_pair_rgb, sizeof s_snapPair);
        s_snapPairMode = host_pair_mode;
        s_snapLpal = host_lpal_on && host_lpal_rows && host_lpal_cnt;
        if (s_snapLpal) {
            const int n = host_lpal_n;
            s_snapLpRows.assign(host_lpal_rows, host_lpal_rows + (size_t)n * LPAL_K);
            s_snapLpCnt.assign(host_lpal_cnt, host_lpal_cnt + n);
            memcpy(s_snapLpBase, host_lpal_base, sizeof s_snapLpBase);
            memcpy(s_snapLpOwner, host_pair_owner, sizeof s_snapLpOwner);
        }
    }
    s_snapMs.store(SDL_GetTicks(), std::memory_order_relaxed);
    s_snapSeq.fetch_add(1, std::memory_order_release);
    { std::lock_guard<std::mutex> lk(s_snapCvMx); }
    s_snapCv.notify_all();
}

// Video > Remaster (host_remaster 1 = Scale2x, 2 = Remaster): the source frame becomes
// a 2x RGB picture. Scale2x (AdvMAME2x) on the RGB values, so two indices of one colour
// count as equal. Remaster then gives each output pixel one of five tones from its
// diagonal neighbours at 1 and 2 output pixels: a shape lit from the upper left gets
// light on its upper-left edge (+2 next to it, +1 one further), shade on its lower-right
// edge (-2 / -1), and the darker side under a brighter shape's lower-right a drop shadow
// (-1). A tone is a step towards white (+) or black (-), so the hue stays the original.
static void remasterFrame(const uint8_t* const* fb, int xres, int yres, const uint32_t* pal,
                          uint8_t mode, std::vector<uint32_t>& out) {
    const int w = xres * 2, h = yres * 2;
    out.resize((size_t)w * h);
    auto src = [&](int y, int x) -> uint32_t {
        y = y < 0 ? 0 : (y >= yres ? yres - 1 : y);
        x = x < 0 ? 0 : (x >= xres ? xres - 1 : x);
        const uint8_t* r = fb[y];
        return r ? pal[r[x ^ 2]] : 0;
    };
    for (int y = 0; y < yres; y++) {
        uint32_t* o0 = &out[(size_t)(2 * y) * w];
        uint32_t* o1 = o0 + w;
        for (int x = 0; x < xres; x++) {
            const uint32_t E = src(y, x), B = src(y - 1, x), H = src(y + 1, x);
            const uint32_t D = src(y, x - 1), F = src(y, x + 1);
            uint32_t e0 = E, e1 = E, e2 = E, e3 = E;
            if (B != H && D != F) {
                if (D == B) e0 = D;
                if (B == F) e1 = F;
                if (D == H) e2 = D;
                if (H == F) e3 = F;
            }
            o0[2 * x] = e0; o0[2 * x + 1] = e1;
            o1[2 * x] = e2; o1[2 * x + 1] = e3;
        }
    }
    if (mode < 2) return;
    // Tones need the unshaded picture to look at, so they go into a second buffer.
    static std::vector<uint32_t> base;
    base = out;
    auto lum = [](uint32_t c) { return (int)((((c >> 16) & 0xFF) * 77 + ((c >> 8) & 0xFF) * 150 + (c & 0xFF) * 29) >> 8); };
    auto at = [&](int y, int x) -> uint32_t {
        y = y < 0 ? 0 : (y >= h ? h - 1 : y);
        x = x < 0 ? 0 : (x >= w ? w - 1 : x);
        return base[(size_t)y * w + x];
    };
    constexpr int kDiff = 24;                       // luma step that counts as an edge
    static const int kLight[3] = {0, 40, 80};       // /256 of the way to white
    static const int kShade[3] = {0, 48, 96};       // /256 of the way to black
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint32_t c = base[(size_t)y * w + x];
            const int L = lum(c);
            const int ul1 = lum(at(y - 1, x - 1)), ul2 = lum(at(y - 2, x - 2));
            const int lr1 = lum(at(y + 1, x + 1)), lr2 = lum(at(y + 2, x + 2));
            int t = 0;
            if (ul1 < L - kDiff) t += 2;                  // lit upper-left edge
            else if (ul2 < L - kDiff) t += 1;
            if (lr1 < L - kDiff) t -= 2;                  // shaded lower-right edge
            else if (lr2 < L - kDiff) t -= 1;
            if (ul1 > L + kDiff || ul2 > L + kDiff) t -= 1;   // drop shadow of a brighter shape
            if (t > 2) t = 2; else if (t < -2) t = -2;
            if (!t) continue;
            int r = (c >> 16) & 0xFF, g = (c >> 8) & 0xFF, b = c & 0xFF;
            if (t > 0) { const int k = kLight[t]; r += (255 - r) * k >> 8; g += (255 - g) * k >> 8; b += (255 - b) * k >> 8; }
            else { const int k = 256 - kShade[-t]; r = r * k >> 8; g = g * k >> 8; b = b * k >> 8; }
            out[(size_t)y * w + x] = (uint32_t)(r << 16 | g << 8 | b);
        }
    }
}

// useSnap: draw the last complete frame; otherwise the live framebuffer (the
// emulator stands still - menu, pause - and the screen is drawn directly).
static void present(SDL_Renderer* ren, SDL_Texture*& tex, int& tw, int& th, bool useSnap) {
    uint8_t** fbLive = VIDEO::vga.frameBuffer;
    const int xres = VIDEO::vga.xres, yres = VIDEO::vga.yres;
    if (!fbLive || xres <= 0 || yres <= 0) return;
    std::unique_lock<std::mutex> snapLk(s_snapMx, std::defer_lock);
    std::vector<const uint8_t*> rows((size_t)yres);
    if (useSnap) {
        snapLk.lock();
        if (s_snapW != xres || s_snapH != yres) { snapLk.unlock(); useSnap = false; }
    }
    for (int y = 0; y < yres; y++)
        rows[y] = useSnap ? &s_snap[(size_t)y * xres] : fbLive[y];
    const uint8_t* const* fb = rows.data();
    const int w = xres * 2, h = yres * 2;
    if (!tex || tw != w || th != h) {
        if (tex) SDL_DestroyTexture(tex);
        tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
        SDL_SetTextureScaleMode(tex, SDL_ScaleModeNearest);
        tw = w; th = h;
    }
    void* pix; int pitch;
    if (SDL_LockTexture(tex, nullptr, &pix, &pitch) != 0) return;
    const bool pair = useSnap ? s_snapPairMode : (bool)host_pair_mode;
    const uint32_t* const palT = useSnap ? s_snapPal : host_palette;
    const uint32_t (*const pairT)[2] = useSnap ? s_snapPair : host_pair_rgb;
    // Same values as the HDMI driver (hdmi.c hdmi_scanline_gray_lut / hdmi_crt_mask):
    // a scanline is the odd output line filled with one grey, the mask multiplies the
    // output columns by a 4-column profile (pitch 2 for the "Grille" levels).
    static const uint32_t kScanGray[5] = {0x202020, 0x101010, 0x202020, 0x404040, 0x606060};
    static const uint16_t kMask[7][4] = {
        {256, 256, 256, 256}, {256, 228, 200, 228}, {256, 207, 159, 207}, {256, 186, 115, 186},
        {256, 171, 256, 171}, {256, 148, 256, 148}, {256, 128, 256, 128}};
    const uint8_t scan = host_scanlines, crt = host_crt <= 6 ? host_crt : 0;
    // With the CRT filter the screen is curved; the mask and scanlines then come from
    // a smooth overlay at window resolution (crtOverlay) - painted into the frame they
    // would be resampled through the warp and alias into moire.
    const bool crtShape = crt != 0;
    const uint16_t* m = kMask[crt];
    auto tap = [](uint32_t c, uint16_t k) -> uint32_t {
        if (k >= 256) return c;
        return ((((c >> 16) & 0xFF) * k >> 8) << 16) | ((((c >> 8) & 0xFF) * k >> 8) << 8) | ((c & 0xFF) * k >> 8);
    };
    // Row palette: the running 16 colours, from the base, with each row's entries.
    const bool lp = pair && (useSnap ? s_snapLpal : (host_lpal_on && host_lpal_rows && host_lpal_cnt));
    const uint16_t* lpRows = lp ? (useSnap ? s_snapLpRows.data() : (const uint16_t*)host_lpal_rows) : nullptr;
    const uint8_t* lpCnt = lp ? (useSnap ? s_snapLpCnt.data() : (const uint8_t*)host_lpal_cnt) : nullptr;
    const int lpN = lp ? (useSnap ? (int)s_snapLpCnt.size() : (int)host_lpal_n) : 0;
    const uint16_t* lpOwner = useSnap ? s_snapLpOwner : host_pair_owner;
    uint32_t lpPal[16];
    if (lp) memcpy(lpPal, useSnap ? s_snapLpBase : host_lpal_base, sizeof lpPal);
    // Remaster works on one palette per frame: not in the pair (hi-res) modes.
    const uint8_t rm = pair ? 0 : host_remaster;
    if (rm) {
        static std::vector<uint32_t> rmOut;
        remasterFrame(fb, xres, yres, palT, rm, rmOut);
        for (int y = 0; y < h; y++) {
            uint32_t* d = (uint32_t*)((uint8_t*)pix + (size_t)y * pitch);
            if ((y & 1) && scan && !crtShape) {
                const uint32_t g = 0xFF000000u | kScanGray[scan];
                for (int x = 0; x < w; x++) d[x] = g;
                continue;
            }
            const uint32_t* s = &rmOut[(size_t)y * w];
            for (int x = 0; x < w; x++)
                d[x] = 0xFF000000u | ((crt && !crtShape) ? tap(s[x], m[x & 3]) : s[x]);
        }
    }
    for (int y = 0; y < yres && !rm; y++) {
        const uint8_t* row = fb[y];
        if (lp && y < lpN)
            for (int j = 0; j < lpCnt[y] && j < LPAL_K; j++) {
                const uint16_t e = lpRows[y * LPAL_K + j];
                lpPal[(e >> 9) & 15] = host_lpal_rgb(e);
            }
        uint32_t* d0 = (uint32_t*)((uint8_t*)pix + (size_t)(2 * y) * pitch);
        uint32_t* d1 = (uint32_t*)((uint8_t*)pix + (size_t)(2 * y + 1) * pitch);
        if (!row) { memset(d0, 0, w * 4); memset(d1, 0, w * 4); continue; }
        for (int x = 0; x < xres; x++) {
            const uint8_t b = row[x ^ 2];
            uint32_t l, r;
            if (lp && lpOwner[b] != 0xFFFF) { l = lpPal[lpOwner[b] >> 4]; r = lpPal[lpOwner[b] & 15]; }
            else if (pair) { l = pairT[b][0]; r = pairT[b][1]; }
            else l = r = palT[b];
            if (crt && !crtShape) { l = tap(l, m[(2 * x) & 3]); r = tap(r, m[(2 * x + 1) & 3]); }
            d0[2 * x] = 0xFF000000u | l;
            d0[2 * x + 1] = 0xFF000000u | r;
        }
        if (scan && !crtShape) { const uint32_t g = 0xFF000000u | kScanGray[scan]; for (int x = 0; x < w; x++) d1[x] = g; }
        else memcpy(d1, d0, (size_t)w * 4);
    }
    if (snapLk.owns_lock()) snapLk.unlock();
    // PICOSPECCY_SHOT=file.bmp:N saves the N-th presented frame; PICOSPECCY_SHOTS=
    // prefix:N saves every N-th as prefix_<frame>.bmp (testing without a display).
    static const char* shot = getenv("PICOSPECCY_SHOT");
    static const char* shots = getenv("PICOSPECCY_SHOTS");
    static uint32_t presented = 0;
    ++presented;
    host_presented = presented;
    // PICOSPECCY_MOUSE=1: a mouse counts as connected (the host has no guest mouse; the
    // K-Mouse presence tests of programs then see one at rest).
    { static const bool mouse = getenv("PICOSPECCY_MOUSE") != nullptr; if (mouse) ESPectrum::mouseSeen = true; }
    // PICOSPECCY_MEMDUMP=file.bin:N writes the Z80's current 64K view (MemESP::readbyte,
    // paging as it is at that presented frame) — code a ROM unpacks into RAM can then
    // be disassembled with tools/z80disasm.py (--raw --org 0).
    if (const char* md = getenv("PICOSPECCY_MEMDUMP")) {
        const char* c = strrchr(md, ':');
        if (c && presented == (uint32_t)atoi(c + 1)) {
            std::string fn(md, (size_t)(c - md));
            if (FILE* f = fopen(fn.c_str(), "wb")) {
                for (uint32_t a = 0; a < 0x10000; a++) fputc(MemESP::readbyte((uint16_t)a), f);
                fclose(f);
            }
        }
    }
    auto save = [&](const std::string& fn) {
        SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom(pix, w, h, 32, pitch, SDL_PIXELFORMAT_ARGB8888);
        if (s) { SDL_SaveBMP(s, fn.c_str()); SDL_FreeSurface(s); fprintf(stderr, "host: saved %s\n", fn.c_str()); }
    };
    auto parse = [](const char* spec, std::string& base) {
        const char* c = strrchr(spec, ':');
        base.assign(spec, c ? (size_t)(c - spec) : strlen(spec));
        return c ? (uint32_t)atoi(c + 1) : 200u;
    };
    // PICOSPECCY_KEYS="frame:Key,frame:Key,..." holds each key (an SDL scancode name:
    // Space, Return, A, F1, ...) from that presented frame for 6 frames — typing
    // without a display (SDL_VIDEODRIVER=dummy), alongside the shots above.
    {
        struct HK { uint32_t at; SDL_Scancode sc; uint32_t hold; };
        static std::vector<HK> hk;
        static bool hkParsed = false;
        if (!hkParsed) {
            hkParsed = true;
            if (const char* ks = getenv("PICOSPECCY_KEYS")) {
                std::string all(ks);
                size_t p = 0;
                while (p < all.size()) {
                    size_t e = all.find(',', p);
                    if (e == std::string::npos) e = all.size();
                    const std::string item = all.substr(p, e - p);
                    const size_t c = item.find(':');
                    if (c != std::string::npos) {
                        // "frame:Key" holds 6 frames; "frame:Key:N" holds N (a long press).
                        std::string name = item.substr(c + 1);
                        uint32_t hold = 6;
                        const size_t h = name.rfind(':');
                        if (h != std::string::npos && h > 0) { hold = (uint32_t)atoi(name.c_str() + h + 1); name.resize(h); }
                        // "," separates the items here: that key is "Comma".
                        const SDL_Scancode sc = name == "Comma" ? SDL_SCANCODE_COMMA : SDL_GetScancodeFromName(name.c_str());
                        if (sc != SDL_SCANCODE_UNKNOWN) hk.push_back({(uint32_t)atoi(item.c_str()), sc, hold});
                        else fprintf(stderr, "host: PICOSPECCY_KEYS: unknown key '%s'\n", name.c_str());
                    }
                    p = e + 1;
                }
            }
        }
        for (const HK& k : hk) {
            if (presented == k.at) key_event(k.sc, true);
            if (presented == k.at + k.hold) key_event(k.sc, false);
        }
    }
    // PICOSPECCY_GENLOG=N: every N presented frames, the instructions the eLeMeNt loop left
    // to the shared one (Z80_JLS.cpp): the top 256-byte PC pages and opcodes, DD/FD chains.
    {
        static const char* gl = getenv("PICOSPECCY_GENLOG");
        static const uint32_t gn = gl ? (uint32_t)atoi(gl) : 0;
        if (gn && presented % gn == 0) {
            extern uint32_t g_host_egPc[256], g_host_egOp[256], g_host_egPfx;
            uint32_t tot = 0; for (int i = 0; i < 256; i++) tot += g_host_egPc[i];
            fprintf(stderr, "host: genlog %u/fr pfx=%u | pc", tot / gn, g_host_egPfx / gn);
            for (int k = 0; k < 8; k++) { int b = 0; for (int i = 1; i < 256; i++) if (g_host_egPc[i] > g_host_egPc[b]) b = i;
                if (!g_host_egPc[b]) break; fprintf(stderr, " %02X00:%u", b, g_host_egPc[b] / gn); g_host_egPc[b] = 0; }
            fprintf(stderr, " | op");
            for (int k = 0; k < 10; k++) { int b = 0; for (int i = 1; i < 256; i++) if (g_host_egOp[i] > g_host_egOp[b]) b = i;
                if (!g_host_egOp[b]) break; fprintf(stderr, " %02X:%u", b, g_host_egOp[b] / gn); g_host_egOp[b] = 0; }
            fprintf(stderr, "\n");
            for (int i = 0; i < 256; i++) g_host_egPc[i] = g_host_egOp[i] = 0;
            g_host_egPfx = 0;
        }
    }
    // PICOSPECCY_PCLOG=from:count prints PC/SP and the bytes at PC once per presented
    // frame for `count` frames from frame `from` (a hang locator, no debugger).
    static const char* pclog = getenv("PICOSPECCY_PCLOG");
    if (pclog) {
        const uint32_t from = (uint32_t)atoi(pclog), cnt = strchr(pclog, ':') ? (uint32_t)atoi(strchr(pclog, ':') + 1) : 16;
        if (presented >= from && presented < from + cnt) {
            const uint16_t pc = Z80::getRegPC(), sp = Z80::getRegSP();
            // dt = host wall time since the previous pclog line: with PICOSPECCY_NO_RT
            // it is the emulation cost of that frame (the expensive frames stand out).
            static auto prev = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            const unsigned dt = (unsigned)std::chrono::duration_cast<std::chrono::microseconds>(now - prev).count();
            prev = now;
            unsigned c0 = 0, c1 = 0;
#if !defined(_WIN32)
            // c0/c1 = CPU time of the core0 / core1 threads in this frame (us): the
            // emulation cost even when the frame is paced to 20 ms.
            static uint64_t p0 = 0, p1 = 0;
            const uint64_t t0 = thread_us(s_c0clk), t1 = s_c1clkSet ? thread_us(s_c1clk) : 0;
            c0 = (unsigned)(t0 - p0); c1 = (unsigned)(t1 - p1); p0 = t0; p1 = t1;
#endif
            // acks / outs: the frame's IM2 acknowledges and OUTs, with the top three ports
            extern uint32_t g_host_outs[256], g_host_out_n;
            using NextInt::g_host_acks;
            static uint32_t pa = 0, po = 0, ph[256];
            const uint32_t acks = g_host_acks - pa, outs = g_host_out_n - po; pa = g_host_acks; po = g_host_out_n;
            uint32_t fh[256]; for (int i = 0; i < 256; i++) { fh[i] = g_host_outs[i] - ph[i]; ph[i] = g_host_outs[i]; }
            char top[64]; int tl = 0; top[0] = 0;
            for (int k = 0; k < 3; k++) { int b = 0; for (int i = 1; i < 256; i++) if (fh[i] > fh[b]) b = i;
                if (!fh[b]) break; tl += snprintf(top + tl, sizeof top - tl, " %02X:%u", b, fh[b]); fh[b] = 0; }
            extern uint32_t g_host_haltT, g_host_idleT;
            static uint32_t pht = 0, pit = 0;
            const uint32_t hT = g_host_haltT - pht, iT = g_host_idleT - pit; pht = g_host_haltT; pit = g_host_idleT;
            // the frame's top interrupted-PC buckets (64 B) with the 8K page mapped there
            static uint32_t pk[1024];
            char tp[96]; int tq = 0; tp[0] = 0;
            uint32_t fk[1024]; for (int i = 0; i < 1024; i++) { fk[i] = NextInt::g_host_ackpc[i] - pk[i]; pk[i] = NextInt::g_host_ackpc[i]; }
            for (int k = 0; k < 4; k++) { int b = 0; for (int i = 1; i < 1024; i++) if (fk[i] > fk[b]) b = i;
                if (!fk[b]) break; tq += snprintf(tp + tq, sizeof tp - tq, " %04X@%02X:%u", b << 6, MemESP::mmu[b >> 7], fk[b]); fk[b] = 0; }
            // the PC's page at every line end (iff-blind, unlike the ack PCs)
            extern uint32_t g_host_linepg[256];
            static uint32_t plp[256];
            uint32_t fl[256]; for (int i = 0; i < 256; i++) { fl[i] = g_host_linepg[i] - plp[i]; plp[i] = g_host_linepg[i]; }
            char lp[64]; int ll = 0; lp[0] = 0;
            for (int k = 0; k < 4; k++) { int b = 0; for (int i = 1; i < 256; i++) if (fl[i] > fl[b]) b = i;
                if (!fl[b]) break; ll += snprintf(lp + ll, sizeof lp - ll, " %02X:%u", b, fl[b]); fl[b] = 0; }
            // INs: the frame's count and top three ports
            extern uint32_t g_host_ins[256], g_host_in_n;
            static uint32_t pin = 0, pih[256];
            const uint32_t ins = g_host_in_n - pin; pin = g_host_in_n;
            uint32_t ih[256]; for (int i = 0; i < 256; i++) { ih[i] = g_host_ins[i] - pih[i]; pih[i] = g_host_ins[i]; }
            char itop[64]; int il = 0; itop[0] = 0;
            for (int k = 0; k < 3; k++) { int b = 0; for (int i = 1; i < 256; i++) if (ih[i] > ih[b]) b = i;
                if (!ih[b]) break; il += snprintf(itop + il, sizeof itop - il, " %02X:%u", b, ih[b]); ih[b] = 0; }
            extern uint32_t g_host_wlo[4]; static uint32_t pwl[4]; uint32_t wl[4];
            for (int i = 0; i < 4; i++) { wl[i] = g_host_wlo[i] - pwl[i]; pwl[i] = g_host_wlo[i]; }
            fprintf(stderr, "host: pclog ins=%u%s | wlo %u %u %u %u\n", ins, itop, wl[0], wl[1], wl[2], wl[3]);
            extern uint32_t g_host_stnew; static uint32_t pstn = 0; const uint32_t stn = g_host_stnew - pstn; pstn = g_host_stnew;
            if (stn > 50) {   // which words of NextLineState changed (word index:count)
                extern uint32_t g_host_stdiff[64]; static uint32_t pd[64];
                fprintf(stderr, "host: stdiff");
                for (int i = 0; i < 64; i++) { const uint32_t d = g_host_stdiff[i] - pd[i]; pd[i] = g_host_stdiff[i]; if (d) fprintf(stderr, " %d:%u", i, d); }
                fprintf(stderr, "\n");
            }
            fprintf(stderr, "host: pclog acks=%u outs=%u haltT=%u idleT=%u%s |%s | lpg%s | stnew=%u\n", acks, outs, hT, iT, top, tp, lp, stn);
            // PICOSPECCY_OPLOG=1: the Next loop's opcode mix over the window's BUSY frames
            // (no HALT / idle skip), printed once at the window end: the base opcodes, the
            // second byte of CB / DD / ED / FD, and the opcodes that left for nx_slow.
            if (getenv("PICOSPECCY_OPLOG")) {
                extern uint32_t g_host_op[256], g_host_pfx[4][256], g_host_slow[256];
                static uint32_t po[256], pp[4][256], ps[256], bo[256], bp[4][256], bs[256], nbusy;
                extern uint32_t g_host_gen, g_host_genpc[4], g_host_slices;
                static uint32_t pg_ = 0, bg = 0, pgq[4], bgq[4], ptt = 0, btt = 0;
                if (hT + iT == 0) btt += g_host_slices - ptt;
                ptt = g_host_slices;
                const bool busy = hT + iT == 0;
                if (busy) nbusy++;
                if (busy) { bg += g_host_gen - pg_; for (int q = 0; q < 4; q++) bgq[q] += g_host_genpc[q] - pgq[q]; }
                pg_ = g_host_gen; for (int q = 0; q < 4; q++) pgq[q] = g_host_genpc[q];

                for (int i = 0; i < 256; i++) {
                    if (busy) { bo[i] += g_host_op[i] - po[i]; bs[i] += g_host_slow[i] - ps[i];
                        for (int k = 0; k < 4; k++) bp[k][i] += g_host_pfx[k][i] - pp[k][i]; }
                    po[i] = g_host_op[i]; ps[i] = g_host_slow[i]; for (int k = 0; k < 4; k++) pp[k][i] = g_host_pfx[k][i];
                }
                if (presented == from + cnt - 1) {
                    uint64_t tot = 0; for (int i = 0; i < 256; i++) tot += bo[i];
                    fprintf(stderr, "host: oplog busy frames=%u insns=%llu (%.0f/frame)\n", nbusy, (unsigned long long)tot, nbusy ? (double)tot / nbusy : 0.0);
                    fprintf(stderr, "host: oplog generic loop %u insns (%.0f/frame), by 16K quarter %u %u %u %u; Next loop entries %.0f/frame\n", bg, nbusy ? (double)bg / nbusy : 0.0, bgq[0], bgq[1], bgq[2], bgq[3], nbusy ? (double)btt / nbusy : 0.0);
                    auto dump = [&](const char* name, uint32_t* h, int n) {
                        uint32_t c[256]; memcpy(c, h, sizeof c);
                        fprintf(stderr, "host: oplog %s:", name);
                        for (int k = 0; k < n; k++) { int b = 0; for (int i = 1; i < 256; i++) if (c[i] > c[b]) b = i;
                            if (!c[b]) break; fprintf(stderr, " %02X:%.2f%%", b, 100.0 * c[b] / (tot ? tot : 1)); c[b] = 0; }
                        fprintf(stderr, "\n");
                    };
                    dump("base", bo, 48); dump("CB", bp[0], 16); dump("DD", bp[1], 16); dump("ED", bp[2], 16); dump("FD", bp[3], 16); dump("slow", bs, 24);
                }
            }
            fprintf(stderr, "host: pclog f=%u dt=%u c0=%u c1=%u PC=%04X SP=%04X [%02X %02X %02X %02X %02X %02X] (SP)=%04X\n", presented, dt, c0, c1, pc, sp,
                    MemESP::readbyte(pc), MemESP::readbyte(pc + 1), MemESP::readbyte(pc + 2), MemESP::readbyte(pc + 3),
                    MemESP::readbyte(pc + 4), MemESP::readbyte(pc + 5), MemESP::readword(sp));
            // PICOSPECCY_PEEK=addr:len[,addr:len] (hex) dumps memory with each pclog line
            if (const char* pk = getenv("PICOSPECCY_PEEK")) {
                for (const char* q = pk; *q;) {
                    const uint32_t a = strtoul(q, nullptr, 16); const char* c = strchr(q, ':');
                    const uint32_t n = c ? strtoul(c + 1, nullptr, 16) : 16;
                    fprintf(stderr, "host: peek %04X:", a);
                    for (uint32_t i = 0; i < n; i++) fprintf(stderr, " %02X", MemESP::readbyte((uint16_t)(a + i)));
                    fprintf(stderr, "\n");
                    const char* nx = strchr(q, ','); if (!nx) break; q = nx + 1;
                }
            }
        }
    }
    // PICOSPECCY_MBR=1 lists the card's partitions the way the menu's source picker
    // sees them (IDE::mbrParts: the four MBR entries and the EBR chain), once.
    static bool mbrDone = false;
    if (!mbrDone && presented == 10 && getenv("PICOSPECCY_MBR")) {
        mbrDone = true;
        IDE::MbrPart p[IDE::MBR_PARTS];
        const int n = IDE::mbrParts(p);
        fprintf(stderr, "host: mbr %d usable, card %u sectors\n", n, (unsigned)p[0].card);
        for (int i = 0; i < IDE::MBR_PARTS; i++)
            if (p[i].type) fprintf(stderr, "host: mbr part %d type %02X lba %u sectors %u\n",
                                   i + 1, (unsigned)p[i].type, (unsigned)p[i].lba, (unsigned)p[i].sectors);
    }
    std::string base;
    if (shot && presented == parse(shot, base)) save(base);
    // PICOSPECCY_SHOTS_FROM / _TO bound the frames PICOSPECCY_SHOTS saves (every frame of
    // a fade without gigabytes of the frames before it).
    static const uint32_t shFrom = getenv("PICOSPECCY_SHOTS_FROM") ? (uint32_t)atoi(getenv("PICOSPECCY_SHOTS_FROM")) : 0;
    static const uint32_t shTo = getenv("PICOSPECCY_SHOTS_TO") ? (uint32_t)atoi(getenv("PICOSPECCY_SHOTS_TO")) : 0xFFFFFFFFu;
    if (shots && presented >= shFrom && presented <= shTo) { const uint32_t n = parse(shots, base); if (n && presented % n == 0) save(base + "_" + std::to_string(presented) + ".bmp"); }
    SDL_UnlockTexture(tex);

    // "Sharp bilinear": enlarge by an integer factor with nearest sampling (every source
    // pixel becomes the same k x k block), then scale that to the window with linear
    // filtering. A non-integer nearest scale makes some pixel rows/columns one screen
    // pixel wider than others, which visibly deforms the 8x8 font.
    int ow = 0, oh = 0;
    SDL_GetRendererOutputSize(ren, &ow, &oh);
    const int bar = host_menu_bar_height(ren);   // the drawn menu bar (not on Windows)
    oh -= bar;
    SDL_Rect dst = {0, 0, ow, oh};
    if ((int64_t)ow * h > (int64_t)oh * w) { dst.w = (int)((int64_t)oh * w / h); dst.x = (ow - dst.w) / 2; }
    else { dst.h = (int)((int64_t)ow * h / w); dst.y = (oh - dst.h) / 2; }
    dst.y += bar;
    int k = (dst.h + h - 1) / h;
    if (k < 1) k = 1;
    if (k > 8) k = 8;
    static SDL_Texture* up = nullptr;
    s_upRef = &up;
    static int uw = 0, uh = 0;
    if (dst.w % w == 0 && dst.h % h == 0) k = 1;   // exact multiple: no second pass needed
    if (crt && k < 2) k = 2;                        // the curved screen samples it linearly
    if (k > 1 && (!up || uw != w * k || uh != h * k)) {
        if (up) SDL_DestroyTexture(up);
        up = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w * k, h * k);
        if (up) SDL_SetTextureScaleMode(up, SDL_ScaleModeLinear);
        uw = w * k; uh = h * k;
    }
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_Texture* src = tex;
    if (k > 1 && up && SDL_SetRenderTarget(ren, up) == 0) {
        SDL_RenderCopy(ren, tex, nullptr, nullptr);
        SDL_SetRenderTarget(ren, nullptr);
        src = up;
    }
    SDL_RenderClear(ren);
    if (!crt || !crtScreen(ren, src, dst, scan, crt, xres, yres)) SDL_RenderCopy(ren, src, nullptr, &dst);
    host_menu_draw(ren);
    oh += bar;
    // PICOSPECCY_WSHOT=file.bmp:N saves the N-th WINDOW image (scaling, CRT shape).
    static const char* wshot = getenv("PICOSPECCY_WSHOT");
    if (wshot) {
        std::string wbase;
        if (presented == parse(wshot, wbase)) {
            SDL_Surface* ws = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
            if (ws && SDL_RenderReadPixels(ren, nullptr, SDL_PIXELFORMAT_ARGB8888, ws->pixels, ws->pitch) == 0) {
                SDL_SaveBMP(ws, wbase.c_str());
                fprintf(stderr, "host: saved %s\n", wbase.c_str());
            }
            if (ws) SDL_FreeSurface(ws);
        }
    }
    SDL_RenderPresent(ren);
}

// The window is kept: position, size and state (maximised / full screen) go to
// window.txt beside sd-folder.txt a moment after they change, at exit and at a
// restart (F12, a new SD folder), and the next start opens the window from it.
// A restart also hands them over in PICOSPECCY_WINDOW=x,y,w,h,state (bit 0 maximised,
// bit 1 full screen), which wins: it works without a writable config folder.
static std::string sdFolderFile(bool mkdirs);
static std::atomic<int> s_winX{0}, s_winY{0}, s_winW{0}, s_winH{0}, s_winState{0};
static std::atomic<uint32_t> s_winDirtyAt{0};   // SDL ticks of the last change not in the file yet, 0 = none
static bool windowLine(char* b, size_t n) {
    if (s_winW.load() <= 0) return false;
    snprintf(b, n, "%d,%d,%d,%d,%d", s_winX.load(), s_winY.load(), s_winW.load(), s_winH.load(), s_winState.load());
    return true;
}
static std::string windowFile(bool mkdirs) {
    std::string f = sdFolderFile(mkdirs);
    const size_t at = f.rfind("sd-folder.txt");
    if (at == std::string::npos) return std::string();
    return f.replace(at, std::string::npos, "window.txt");
}
static void windowSave() {
    char b[80];
    s_winDirtyAt = 0;
    if (!windowLine(b, sizeof b)) return;
    const std::string f = windowFile(true);
    FILE* fp = f.empty() ? nullptr : fopen(f.c_str(), "wb");
    if (!fp) return;
    fprintf(fp, "%s\n", b);
    fclose(fp);
}
extern "C" { volatile int host_blank = 0; }
extern "C" void host_window_keep(void) {
    char b[80];
    if (!windowLine(b, sizeof b)) return;
#ifdef _WIN32
    _putenv_s("PICOSPECCY_WINDOW", b);
#else
    setenv("PICOSPECCY_WINDOW", b, 1);
#endif
    windowSave();
}
static void windowTrack(SDL_Window* win) {
    const Uint32 f = SDL_GetWindowFlags(win);
    const bool full = f & SDL_WINDOW_FULLSCREEN_DESKTOP, maxi = f & SDL_WINDOW_MAXIMIZED;
    const int st = (maxi ? 1 : 0) | (full ? 2 : 0);
    int x = s_winX, y = s_winY, w = s_winW, h = s_winH;
    if (!full && !maxi && !(f & SDL_WINDOW_MINIMIZED)) {
        SDL_GetWindowPosition(win, &x, &y);
        SDL_GetWindowSize(win, &w, &h);
#ifndef _WIN32
        // X11 reports the client area's corner but places a new window by its frame's:
        // without this the window went down by a title bar at every start.
        int top = 0, left = 0;
        if (SDL_GetWindowBordersSize(win, &top, &left, nullptr, nullptr) == 0) { x -= left; y -= top; }
#endif
    }
    if (st == s_winState && x == s_winX && y == s_winY && w == s_winW && h == s_winH) return;
    s_winState = st; s_winX = x; s_winY = y; s_winH = h; s_winW = w;
    const uint32_t t = SDL_GetTicks();
    s_winDirtyAt = t ? t : 1;
}

// The SD card folder picked from the File menu, kept outside the folder itself:
// %APPDATA%/pico-speccy-host/sd-folder.txt (~/.config/... elsewhere). --root wins.
static std::string sdFolderFile(bool mkdirs) {
#ifdef _WIN32
    const char* base = getenv("APPDATA");
#else
    const char* base = getenv("XDG_CONFIG_HOME");
    std::string home;
    if (!base || !*base) { const char* h = getenv("HOME"); home = std::string(h ? h : ".") + "/.config"; base = home.c_str(); }
#endif
    if (!base || !*base) return std::string();
    const std::string dir = std::string(base) + "/pico-speccy-host";
    if (mkdirs) mkdir(dir.c_str(), 0755);
    return dir + "/sd-folder.txt";
}
static std::string loadSdFolder() {
    const std::string f = sdFolderFile(false);
    FILE* fp = f.empty() ? nullptr : fopen(f.c_str(), "rb");
    if (!fp) return std::string();
    char buf[1024];
    const size_t n = fread(buf, 1, sizeof buf - 1, fp);
    fclose(fp);
    std::string s(buf, n);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return s;
}
static bool saveSdFolder(const std::string& dir) {
    const std::string f = sdFolderFile(true);
    FILE* fp = f.empty() ? nullptr : fopen(f.c_str(), "wb");
    if (!fp) return false;
    fprintf(fp, "%s\n", dir.c_str());
    return fclose(fp) == 0;
}
// The emulator takes its folder once, at start: a new one is a restart, without the
// --root of this run so the pick holds.
static void switchSdFolder(const std::string& dir) {
    if (!saveSdFolder(dir)) { fprintf(stderr, "host: cannot save the SD folder choice\n"); return; }
    fprintf(stderr, "host: SD card folder -> %s, restarting\n", dir.c_str());
    host_reboot_set_root(dir.c_str());   // the reboot inside the process starts from it
    int w = 1;
    for (int r = 1; host_argv[r]; r++) {
        if (!strcmp(host_argv[r], "--root") && host_argv[r + 1]) { r++; continue; }
        host_argv[w++] = host_argv[r];
    }
    host_argv[w] = nullptr;
    watchdog_reboot(0, 0, 0);
}

static void setFullscreen(SDL_Window* win, bool on) {
    if (on) host_menu_fullscreen(win, true);
    SDL_SetWindowFullscreen(win, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
    if (!on) host_menu_fullscreen(win, false);
    SDL_ShowCursor(on ? SDL_DISABLE : SDL_ENABLE);
}

int main(int argc, char** argv) {
    host_argv = argv;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--sd") && i + 1 < argc) host_sd_path = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) host_root = argv[++i];
        else if (!strcmp(argv[i], "--sd2") && i + 1 < argc) host_root2 = argv[++i];
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("usage: %s [--root DIR] [--sd card.img] [--sd2 DIR2]\n"
                   "  DIR:      the folder the emulator sees as its SD card (default ~/pico-speccy)\n"
                   "  DIR2:     the folder behind the \"SD2:\" volume (another partition of the card,\n"
                   "            F5 > SD partition N; the partition list itself comes from card.img)\n"
                   "  card.img: optional raw card image for the devices that read the card by\n"
                   "            sector (Next DivSD, Z-Controller, NeoGS SD)\n",
                   argv[0]);
            return 0;
        }
    }
    // The block size we ask the audio server for becomes its whole graph's cycle.
    // 512/48000 (10.7 ms) was missed about once a second on a laptop in a
    // power-saving profile: xruns in the sound card's node, heard as distortion
    // "in places" (pw-top ERR growing; forcing quantum 2048 stopped it,
    // 2026-10-26). So ask for 2048 (43 ms); the ring in host_audio.cpp keeps its
    // own cushion above that. pipewire-pulse turns PULSE_LATENCY_MSEC into a
    // quarter-size fragment (60 ms -> 469 frames at 31250), hence 200 here.
    // A value already in the environment wins.
#ifndef _WIN32
    setenv("PIPEWIRE_LATENCY", "2048/48000", 0);
    setenv("PULSE_LATENCY_MSEC", "200", 0);
#endif
    if (host_root.empty()) host_root = loadSdFolder();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    int wx = SDL_WINDOWPOS_CENTERED, wy = SDL_WINDOWPOS_CENTERED, ww = 640 * 2, wh = 480 * 2, wstate = 0;
    {   // the window of the process we restarted from, else the one of the last run
        char line[80] = "";
        if (const char* g = getenv("PICOSPECCY_WINDOW")) snprintf(line, sizeof line, "%s", g);
        else {
            const std::string f = windowFile(false);
            if (FILE* fp = f.empty() ? nullptr : fopen(f.c_str(), "rb")) {
                if (!fgets(line, sizeof line, fp)) line[0] = 0;
                fclose(fp);
            }
        }
        int x, y, w, h, st;
        if (sscanf(line, "%d,%d,%d,%d,%d", &x, &y, &w, &h, &st) == 5 && w >= 160 && h >= 120) { wx = x; wy = y; ww = w; wh = h; wstate = st; }
    }
    // Full screen / maximised from the first frame: set after the window is up it
    // shows the plain window for a moment first.
    SDL_Window* win = SDL_CreateWindow("pico-speccy", wx, wy, ww, wh, SDL_WINDOW_RESIZABLE |
                                       ((wstate & 2) ? SDL_WINDOW_FULLSCREEN_DESKTOP : (wstate & 1) ? SDL_WINDOW_MAXIMIZED : 0));
    SDL_Renderer* ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_PRESENTVSYNC) : nullptr;
    if (!ren && win) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);   // black until the first frame, not the window's own background
    SDL_RenderClear(ren);
    SDL_RenderPresent(ren);
    host_menu_init(win);
    host_kbdgrab_init(win);
    if (wstate & 2) {
        host_menu_fullscreen(win, true);
        SDL_ShowCursor(SDL_DISABLE);
    }
    // The Windows menu bar pushed the client area down by its height: put it back.
    if (!wstate && wx != (int)SDL_WINDOWPOS_CENTERED) SDL_SetWindowPosition(win, wx, wy);
    if (wstate && wx != (int)SDL_WINDOWPOS_CENTERED) { s_winX = wx; s_winY = wy; s_winW = ww; s_winH = wh; }
    s_winState = wstate;
    windowTrack(win);
    const Uint32 winBorn = SDL_GetTicks();
    // The grab starts with the first focus (PICOSPECCY_NOGRAB=1: only on Ctrl+Alt+G).
    bool grabPending = !getenv("PICOSPECCY_NOGRAB");
    const bool keyTrace = getenv("PICOSPECCY_KEYTRACE") != nullptr;   // every SDL key event to the log
    {   // the monitor's refresh, until the presents measure it (V-Sync on)
        SDL_DisplayMode dm;
        if (win && SDL_GetWindowDisplayMode(win, &dm) == 0 && dm.refresh_rate >= 30 && dm.refresh_rate <= 240) {
            s_display_hz_sdl = (double)dm.refresh_rate;
            s_display_hz.store(s_display_hz_sdl);
        }
    }

    // A firmware reboot puts the emulator's memory back to what it is right here and
    // starts these threads again (host_reboot.cpp); the window is not touched.
    std::thread([] {}).join();   // the thread runtime's own one-time setup, before the copy
    host_reboot_mark();
    auto startEmulator = [] {
        std::thread(core0_main).detach();
        std::thread(vsync_loop).detach();
    };
    startEmulator();

    SDL_Texture* tex = nullptr;
    int tw = 0, th = 0;
    uint32_t shown = 0;
    uint32_t f1Release = 0;   // File > Settings: F1 is held for a few frames, then let go
    while (!s_quit) {
        SDL_Event e;
        if (host_reboot_req) {
            // Black instead of the last frame, then the emulator from scratch.
            if (tex) { SDL_DestroyTexture(tex); tex = nullptr; }
            tw = th = 0;
            if (s_ovRef && *s_ovRef) SDL_DestroyTexture(*s_ovRef);
            if (s_upRef && *s_upRef) SDL_DestroyTexture(*s_upRef);
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
            SDL_RenderClear(ren);
            SDL_RenderPresent(ren);
            host_audio_close();
            const bool grab = host_kbdgrab_on();
            const bool mgrab = host_mousegrab_on();
            const int kx = s_winX, ky = s_winY, kw = s_winW, kh = s_winH;
            host_reboot_apply();
            // Every variable of the program is now what it was before the first start:
            // what this loop and the window know better goes back in.
            if (*host_reboot_root()) {
                host_root = host_reboot_root();
                fprintf(stderr, "host: SD card folder is %s\n", host_root.c_str());
            }
            host_butter_clear();
            s_winX = kx; s_winY = ky; s_winW = kw; s_winH = kh;
            windowTrack(win);
            host_kbdgrab_set(win, grab);
            host_mousegrab_set(win, mgrab);   // SDL still holds the pointer: the flag went back with .data
            host_menu_fullscreen(win, (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0);
            {   // the pads were opened by the emulator that is gone
                SDL_Event pe{};
                pe.type = SDL_CONTROLLERDEVICEADDED;
                host_pads_event(pe);
            }
            shown = 0;
            f1Release = 0;
            startEmulator();
            continue;
        }
        // PICOSPECCY_SD_SWITCH=frame:dir picks that SD folder at the presented frame, as
        // File > SD Card Folder does after its dialog (bench: the dialog cannot be driven).
        static const char* const sw = getenv("PICOSPECCY_SD_SWITCH");
        if (sw) {
            const char* dir = strchr(sw, ':');
            if (dir && host_presented >= (uint32_t)atoi(sw) && !host_reboot_req && host_root != dir + 1) switchSdFolder(dir + 1);
        }
        if (host_blank) {   // restarting (host_platform.cpp): black until the new window is there
            SDL_PumpEvents();
            SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
            SDL_RenderClear(ren);
            SDL_RenderPresent(ren);
            SDL_Delay(10);
            continue;
        }
        if (const uint32_t d = s_winDirtyAt.load()) if (SDL_GetTicks() - d > 700) windowSave();
        // Started full screen or maximised: the first time the window is plain again it
        // takes the kept size and place (it was created without the menu bar in it).
        if (wstate && SDL_GetTicks() - winBorn > 500 &&
            !(SDL_GetWindowFlags(win) & (SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED))) {
            wstate = 0;
            if (wx != (int)SDL_WINDOWPOS_CENTERED) { SDL_SetWindowSize(win, ww, wh); SDL_SetWindowPosition(win, wx, wy); }
        }
        while (SDL_PollEvent(&e)) {
            if (mouse_sdl_event(e)) continue;   // a grabbed mouse is the machine's, not the menu bar's
            bool eaten = false;
            switch (host_menu_event(win, ren, e, eaten)) {
            case HOST_MENU_SD_FOLDER: host_menu_pick_folder(win, host_root); break;
            case HOST_MENU_SD_PICKED: {
                std::string dir;
                if (host_menu_take_folder(dir) && dir != host_root) switchSdFolder(dir);
                break;
            }
            case HOST_MENU_SETTINGS:
                key_event(SDL_SCANCODE_F1, true);
                f1Release = SDL_GetTicks() + 100;
                break;
            case HOST_MENU_GRAB: host_kbdgrab_set(win, !host_kbdgrab_on()); break;
            case HOST_MENU_GRAB_MOUSE: host_mousegrab_set(win, !host_mousegrab_on()); break;
            case HOST_MENU_EXIT: s_quit = true; break;
            default: break;
            }
            if (eaten) continue;
            if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) && keyTrace)
                fprintf(stderr, "host: key %s sc=%d (%s) mod=%04x repeat=%d grab=%d\n", e.type == SDL_KEYDOWN ? "down" : "up  ",
                        (int)e.key.keysym.scancode, SDL_GetScancodeName(e.key.keysym.scancode), (unsigned)e.key.keysym.mod,
                        (int)e.key.repeat, (int)host_kbdgrab_on());
            host_pads_event(e);
            if (e.type == SDL_WINDOWEVENT) windowTrack(win);
            if (e.type == SDL_QUIT) s_quit = true;
            else if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED && grabPending) {
                grabPending = false;
                host_kbdgrab_set(win, true);
            }
            else if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) && !e.key.repeat) {
                // Alt+Enter toggles full screen; that Enter (down and up) never reaches
                // the emulator. The Alt itself has already gone through as usual.
                static bool enterEaten = false, gEaten = false, mEaten = false;
                // Letters go by what the key cap says, not by where the key sits: a
                // scancode is a position on a US board, so QWERTZ swapped Y and Z and
                // AZERTY moved A, Q, W, Z and M (client report, 2026-12-31). A layout
                // without Latin letters (Russian) gives no a..z here and keeps the
                // positions. The release goes to the key the press went to, whatever
                // the layout has become in between.
                static SDL_Scancode pressedAs[SDL_NUM_SCANCODES];
                const SDL_Scancode phys = e.key.keysym.scancode;
                SDL_Scancode sc = phys;
                if (e.type == SDL_KEYDOWN) {
                    const SDL_Keycode sym = e.key.keysym.sym;
                    if (sym >= SDLK_a && sym <= SDLK_z) sc = (SDL_Scancode)(SDL_SCANCODE_A + (sym - SDLK_a));
                    if (phys < SDL_NUM_SCANCODES) pressedAs[phys] = sc;
                } else if (phys < SDL_NUM_SCANCODES && pressedAs[phys] != SDL_SCANCODE_UNKNOWN) {
                    sc = pressedAs[phys];
                    pressedAs[phys] = SDL_SCANCODE_UNKNOWN;
                }
                const bool enter = sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER;
                if (enter && e.type == SDL_KEYDOWN && (e.key.keysym.mod & KMOD_ALT)) {
                    setFullscreen(win, !(SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN_DESKTOP));
                    windowTrack(win);
                    enterEaten = true;
                } else if (enter && e.type == SDL_KEYUP && enterEaten) {
                    enterEaten = false;
                } else if (sc == SDL_SCANCODE_G && e.type == SDL_KEYDOWN && (e.key.keysym.mod & KMOD_CTRL) &&
                           (e.key.keysym.mod & KMOD_ALT)) {
                    // Ctrl+Alt+G gives the keyboard back to the desktop (and takes it again).
                    grabPending = false;
                    host_kbdgrab_set(win, !host_kbdgrab_on());
                    gEaten = true;
                } else if (sc == SDL_SCANCODE_G && e.type == SDL_KEYUP && gEaten) {
                    gEaten = false;
                } else if (sc == SDL_SCANCODE_M && e.type == SDL_KEYDOWN && (e.key.keysym.mod & KMOD_CTRL) &&
                           (e.key.keysym.mod & KMOD_ALT)) {
                    // Ctrl+Alt+M gives the mouse to the emulated machine (and takes it back).
                    host_mousegrab_set(win, !host_mousegrab_on());
                    mEaten = true;
                } else if (sc == SDL_SCANCODE_M && e.type == SDL_KEYUP && mEaten) {
                    mEaten = false;
                } else if (sc == SDL_SCANCODE_NUMLOCKCLEAR && host_under_wine()) {
                    // Wine's lock-state sync, not a key press (host_kbdgrab.cpp).
                } else key_event(sc, e.type == SDL_KEYDOWN);
            }
        }
        {   // Report audio underruns (the callback ran dry), at most every 5 s.
            extern volatile uint32_t g_pcm_hold_ct;
            static uint32_t lastHold = 0, lastTick = 0;
            const uint32_t now = SDL_GetTicks();
            if (now - lastTick > 5000) {
                lastTick = now;
                const uint32_t h = g_pcm_hold_ct;
                extern volatile uint32_t host_au_in, host_au_out, host_au_fmin, host_au_fmax, host_au_stall;
                uint32_t host_audio_target();
                static uint32_t lastInt = 0;
                const uint32_t gi = GS::int_count, gsInt = (gi - lastInt) / 5;
                lastInt = gi;
                if (getenv("PICOSPECCY_AUDIO_TRACE") && GS::enabled)
                {
                    static uint64_t lastBusy = 0;
                    const uint64_t b = host_gs_busy_us;
                    fprintf(stderr, "host: GS %u int/s (37500 = real time), GS-Z80 busy %u%%%s\n", gsInt,
                            (unsigned)((b - lastBusy) / 50000), GS::idleThrottled ? " [idle throttle]" : "");
                    lastBusy = b;
                }
                if (getenv("PICOSPECCY_AUDIO_TRACE"))
                    fprintf(stderr, "host: audio in %u/s out %u/s fill %u..%u target %u dry %u (emulator stopped %u)\n",
                            host_au_in / 5, host_au_out / 5, host_au_fmin, host_au_fmax, host_audio_target(),
                            h - lastHold, host_au_stall);
                else if (h != lastHold) {
                    // A dry ring while the emulator stands still (menu, file load)
                    // is harmless; only the rest is an audible underrun.
                    const uint32_t real = (h - lastHold) - host_au_stall;
                    fprintf(stderr, "host: audio ran dry %u time(s) (emulator stopped: %u, underrun: %u, cushion %u)\n",
                            h - lastHold, host_au_stall, real, host_audio_target());
                }
                if (host_vsync_dropped) {
                    fprintf(stderr, "host: %u V-Sync tick(s) dropped (emulator more than 5 frames behind)\n",
                            host_vsync_dropped);
                    host_vsync_dropped = 0;
                }
                {   // the ring overflowed and old samples were thrown away (a click)
                    extern volatile uint32_t host_au_dropped;
                    if (host_au_dropped) {
                        fprintf(stderr, "host: audio overflow, %u samples dropped\n", host_au_dropped);
                        host_au_dropped = 0;
                    }
                }
                host_au_in = host_au_out = host_au_stall = 0; host_au_fmin = 0xFFFFFFFF; host_au_fmax = 0;
                lastHold = h;
            }
        }
        if (f1Release && (int32_t)(SDL_GetTicks() - f1Release) >= 0) {
            key_event(SDL_SCANCODE_F1, false);
            f1Release = 0;
        }
        host_pads_sample();
        // A new complete frame from the emulator: show it. No frame for 100 ms (the
        // menu, a pause): fall back to the live framebuffer on the V-Sync tick.
        const uint32_t f = host_frames.load();
        const uint32_t sq = s_snapSeq.load(std::memory_order_acquire);
        static uint32_t shownSeq = 0;
        const bool snapFresh = SDL_GetTicks() - s_snapMs.load(std::memory_order_relaxed) < 100;
        // The machine is paced by the tick thread; the window only shows the last
        // complete frame as soon as there is one (the emulator stands still - menu,
        // pause - : the live framebuffer, on the tick). A present that comes back
        // late repeats a frame on screen and nothing else.
        static uint32_t lastPresentMs = 0;
        static uint64_t lastPresentUs = 0;
        const bool newFrame = sq != shownSeq;
        if (newFrame || (!snapFresh && f != shown) || SDL_GetTicks() - lastPresentMs > 50 || host_menu_dirty()) {
            const bool useSnap = newFrame || snapFresh;
            shownSeq = sq; shown = f;
            present(ren, tex, tw, th, useSnap);
            const uint64_t now = time_us_64();
            lastPresentMs = SDL_GetTicks();
            // The monitor's refresh, measured from vsync-blocked presents while
            // V-Sync paces the machine (SDL says 60 for a 59.82 Hz panel). Only gaps
            // near one refresh count - not a stall, not a skipped vblank - and the
            // figure stays within 10% of SDL's: a present that does not block at all
            // would otherwise measure our own tick rate back into itself.
            if (Config::v_sync_enabled && newFrame && lastPresentUs) {
                const uint64_t gap = now - lastPresentUs;
                const double period = 1e6 / s_display_hz_sdl;
                if (gap > period * 0.6 && gap < period * 1.5) {
                    double v = s_display_hz.load() * 0.98 + (1e6 / (double)gap) * 0.02;
                    if (v < s_display_hz_sdl * 0.9) v = s_display_hz_sdl * 0.9;
                    if (v > s_display_hz_sdl * 1.1) v = s_display_hz_sdl * 1.1;
                    s_display_hz.store(v);
                }
            }
            lastPresentUs = now;
        } else {
            // Nothing to show: wait for the next snapshot (or 4 ms, for events and
            // the menu's own redraws).
            std::unique_lock<std::mutex> lk(s_snapCvMx);
            s_snapCv.wait_for(lk, std::chrono::milliseconds(4),
                              [&] { return s_snapSeq.load(std::memory_order_acquire) != shownSeq || s_quit; });
        }
    }
    windowSave();
    host_fatfs_flush_all();   // buffered writes of files the firmware left open
    host_sd_flush();   // the guest's last writes into the folder card
    SDL_Quit();
#ifdef HOST_COVERAGE
    __gcov_dump();
#endif
    _exit(0);
}
