// pico-speccy — action leaves of the new fullscreen menu (see UiActions.h).

#include "OSDNewMenu.h"
#include <vector>


#include "UiActions.h"
#include "UiStrings.h"
#include "UiNav.h"
#include "UiStage.h"
#include "UiBrowser.h"
#include "UiDialog.h"
#include "UiGfx.h"
#include "OSDMain.h"
#include "speccy/machines/Timex.h"
#include "speccy/machines/If2.h"
#include "speccy/machines/Element/Element.h"
#include "speccy/machines/Enterprise/Ep.h"
#include "app/Config.h"
#include "app/ESPectrum.h"
#include "speccy/core/Snapshot.h"
#include "fs/FileUtils.h"
#include "app/messages.h"          // MOS_FILE, NO_RAM_FILE — data, not menu markup
#include "fatfs/ff.h"
#include "speccy/devices/tape/Tape.h"
#include "fs/ZipExtract.h"
#include "speccy/z80/z80.h"
#include "speccy/z80/z80operations.h"
#include "speccy/core/MemESP.h"
#include "speccy/devices/disk/DiskSlots.h"
#include "speccy/devices/sound/MidiSynth.h"
#include "app/Debug.h"
#include "app/TryAlloc.h"
#include "app/Buffer.h"      // Buffer::pcold: cold UI tables
#include "speccy/devices/zifi/ZiFi.h"
#include "net/ZiFiAT.h"
#include "drivers/board/BoardDesc.h"
#include "drivers/board/BoardPins.h"
#include "speccy/video/Video.h"
#include "kbd_img.h"
#include "UiLogo.h"
#include "miniz/miniz.h"   // tinfl: the About logo
#include "UiRender.h"   // SYM_* glyphs
#include "UiJoy.h"
#include "LEDIndicators.h"
#include <pico/bootrom.h>
#include "app/ScanLite.h"
#include "speccy/core/Rzx.h"
#include "speccy/core/Pss.h"
#if PICOSPECCY_WIFI
#include "net/BtHost.h"
#endif

// DS80 state + the standard Profi/ZX 16-colour palette (Video.cpp / vga.c): the ZX
// keyboard page swaps to it so the bitmap keeps its own colours.
extern "C" volatile bool profi_ds80_active;
extern "C" const uint32_t profi_default_palette16[16];

#if ZIFI_NET_CLIENT
// Classic self-contained dialogs in OSDMain.cpp (deliberately non-static there).
void ftpServerRun();
void netHttpTestUrl(const std::string& url);
#endif

namespace nm {

void act_todo() {
    OSD::showTextDialog(TXT_TODO_TITLE, TXT_TODO_BODY);
}

// ── Help ───────────────────────────────────────────────────────────────────────
// The hot-key list, the ZX keyboard bitmap and the About animation are still inline
// in do_OSD's dispatcher; lifting them into reusable functions happens with the Help
// branch itself.
void act_helpHotkeys()    { uiTextPage(TXT_HELP_KEYS, ::hotkeysText()); }

// Wait until the user closes an info page (Enter / Esc / F1 / Left).
//
// ONE physical key injects SEVERAL virtual events into the SAME queue: the rules
// layer (InputRules.cpp) pushes VK_MENU_LEFT +
// VK_LEFT for a single Left press, and the pads do the same. A page that leaves on
// the FIRST event it sees therefore hands the rest to nm::runInternal's key loop,
// which acts on the VK_MENU_LEFT still sitting in the queue and leaves the menu
// level as well ("Left closed the page AND jumped up a level"; Esc/F1 queue one
// event each, which is why they behaved). So: only the menu-level keys close, and
// whatever the same press queued behind them is drained before returning.
static void uiWaitPageClose() {
    auto kbd = ESPectrum::PS2Controller.keyboard();
    fabgl::VirtualKeyItem k;
    while (1) {
        if (kbd->virtualKeyAvailable() && ESPectrum::readKbd(&k) && k.down) {
            if (k.vk == fabgl::VK_MENU_ENTER || k.vk == fabgl::VK_ESCAPE ||
                k.vk == fabgl::VK_F1 || k.vk == fabgl::VK_MENU_LEFT) {
                fabgl::VirtualKeyItem d;
                while (kbd->virtualKeyAvailable()) kbd->getNextVirtualKey(&d);
                OSD::clickNoPause();
                return;
            }
        }
        uiIdle(10);
    }
}
// ZX keyboard bitmap in a new-UI page. The image itself keeps its authentic ZX
// colours: indices 0..15 belong to the guest palette in standard mode, our block
// lives at 152+ — the two coexist.
//
// DS80 has 16 palette entries in total and they ARE the UI palette while the menu is
// open, so the picture — whose pixel values are ZX colour indices, drawn through
// zxColor() below — would render in interface greys. This page therefore borrows the
// STANDARD ZX palette for its lifetime instead: it covers the whole screen, so no
// guest content pays for the swap, and its chrome is drawn from three of those
// entries (0 black, 7 grey, 15 white). In DS80 palByte(c) == c, so a cast of a
// literal IS a palette index; in standard mode the same locals hold the UI roles.
static void uiZxKeyboardPage() {
    const bool zxpal = Sf.ds80 && profi_ds80_active;
    if (zxpal) {
        gfxSuspendPalette();                                 // hand the UI palette back
        VIDEO::applyUiDS80Palette(profi_default_palette16);  // ... and take ZX instead
    } else {
        gfxResumePalette();
    }
    const UiColor k_bg  = zxpal ? (UiColor)0  : C_BG;
    const UiColor k_pnl = zxpal ? (UiColor)0  : C_PANEL;
    const UiColor k_sep = zxpal ? (UiColor)7  : C_SEP;
    const UiColor k_ttl = zxpal ? (UiColor)15 : C_WHITE;
    const UiColor k_dim = zxpal ? (UiColor)7  : C_TEXT_DIM;
    const UiColor k_ft  = zxpal ? (UiColor)0  : C_FOOT_BG;

    const int sc  = Sf.glyphScale;
    const int margin = 2 * sc;
    const int ix = margin + sc, iy = 3;
    const int iw = Sf.w - 2 * ix, ih = Sf.h - iy - 3;
    const int hdr_h = UI_FONT_H + 6, foot_h = UI_FONT_H + 4;
    const int pad = 2 * sc;      // the shared chrome inset (menu/browser use 2*sc)

    fill(0, 0, Sf.w, Sf.h, k_bg);
    roundRect(margin, iy - 1, Sf.w - 2 * margin, ih + 2, 4, k_sep, k_pnl);
    fill(ix, iy, iw, hdr_h, k_pnl);
    rainbow(ix + pad, iy + 3);   // its three inks land on ZX brights in DS80 — still a rainbow
    text(ix + pad + rainbowW() + 2 * pad, iy + 4, TXT_HELP_ZXKBD, k_ttl);
    hline(ix, iy + hdr_h - 1, iw, k_sep);
    const int fy = iy + ih - foot_h;
    fill(ix, fy, iw, foot_h, k_ft);
    hline(ix, fy, iw, k_sep);
    text(ix + pad, fy + 3, "Esc Close", k_dim);
    roundRectBorder(margin, iy - 1, Sf.w - 2 * margin, ih + 2, 4, k_sep, k_bg);

    // The bitmap, centred in the body on its own black card (its native paper).
    // fillRect/dotFast are the legacy API: they address the framebuffer in BYTES,
    // which in DS80 is half a logical column — so the picture is placed on halved
    // coordinates and comes out 2 px per pixel, the same 2x the DS80 text uses.
    const int body_y = iy + hdr_h, body_h = fy - body_y;
    const int step = zxpal ? 2 : 1;                       // logical px per image px
    const int bx = (Sf.w - KBD_IMG_W * step) / 2;         // logical
    const int by = body_y + (body_h - KBD_IMG_H) / 2;
    // The legacy API addresses the whole framebuffer: in the big HDMI modes
    // (1024x768 x4, 800x600 x3) the menu surface is a window into it, Sf.fbx/Sf.oy
    // in (0 elsewhere). The black card is clipped to that window: at 256 px it is
    // 2 px wider than the surface.
    const int fbx = Sf.fbx + (zxpal ? (bx >> 1) : bx);   // byte column
    const int fby = Sf.oy + by;
    {
        int cx0 = (zxpal ? (bx >> 1) : bx) - 2, cx1 = cx0 + KBD_IMG_W + 4;
        const int sw = zxpal ? Sf.w / 2 : Sf.w;
        if (cx0 < 0) cx0 = 0;
        if (cx1 > sw) cx1 = sw;
        VIDEO::vga.fillRect(Sf.fbx + cx0, fby - 2, cx1 - cx0, KBD_IMG_H + 4, zxColor(0, 0));
    }
    // Runs straight from flash (kbd_img.cpp): a byte = (run - 1) << 3 | colour, the
    // runs cross row ends. Colour 0 = skip.
    {
        int x = 0, y = 0;
        for (unsigned t = 0; t < KBD_IMG_RLE_LEN && y < KBD_IMG_H; t++) {
            const uint8_t b = kbd_img_rle[t];
            const uint8_t idx = b & 7;
            const uint8_t col = zxColor(idx, 0);
            for (int run = (b >> 3) + 1; run > 0 && y < KBD_IMG_H; run--) {
                if (idx) VIDEO::vga.dotFast(fbx + x, fby + y, col);
                if (++x == KBD_IMG_W) { x = 0; y++; }
            }
        }
    }

    // Drain the opening Enter, then any of the closing keys leaves.
    {
        auto kbd = ESPectrum::PS2Controller.keyboard();
        fabgl::VirtualKeyItem d;
        while (kbd->virtualKeyAvailable()) kbd->getNextVirtualKey(&d);
    }
    uiWaitPageClose();
    // Give the ZX palette back and re-install the UI's, so the menu we return to is
    // painted in its own colours again.
    if (zxpal) {
        VIDEO::restoreUiDS80Palette();
        gfxResumePalette();
    }
}

void act_helpZxKeyboard() { uiZxKeyboardPage(); }
// About: one scrollable page — the logo card on top, the credits below, both
// moving together (option A). The logo's 31 colours fill every free palette
// slot around the UI block for the duration of the page (UiLogo.h). DS80 has no
// free slots — it gets the text page alone.
extern "C" void graphics_set_palette(uint8_t i, uint32_t color888);

static void uiAboutPage() {
    gfxResumePalette();
    const int sc  = Sf.glyphScale;
    const int margin = 2 * sc;
    const int ix = margin + sc, iy = 3;
    const int iw = Sf.w - 2 * ix, ih = Sf.h - iy - 3;
    const int hdr_h = UI_FONT_H + 6, foot_h = UI_FONT_H + 4;
    const int pad = 2 * sc;
    const int lh  = UI_FONT_H + 2;

    // chrome
    fill(0, 0, Sf.w, Sf.h, C_BG);
    roundRect(margin, iy - 1, Sf.w - 2 * margin, ih + 2, 4, C_SEP, C_PANEL);
    fill(ix, iy, iw, hdr_h, C_PANEL);
    rainbow(ix + pad, iy + 3);
    text(ix + pad + rainbowW() + 2 * pad, iy + 4, TXT_HELP_ABOUT, C_WHITE);
    const char* ver = "v" PORT_VERSION;
    text(ix + iw - textWidth(ver) - pad, iy + 4, ver, C_TEXT_DIM);
    hline(ix, iy + hdr_h - 1, iw, C_SEP);
    const int fy = iy + ih - foot_h;
    fill(ix, fy, iw, foot_h, C_FOOT_BG);
    hline(ix, fy, iw, C_SEP);
    text(ix + pad, fy + 3, SYM_UP SYM_DOWN " Scroll   Esc Close", C_TEXT_DIM);
    roundRectBorder(margin, iy - 1, Sf.w - 2 * margin, ih + 2, 4, C_SEP, C_BG);

    for (int i = 0; i < UI_LOGO_COLORS; i++)
        graphics_set_palette(ui_logo_slot((uint8_t)i), ui_logo_pal[i]);
    // The index image is raw deflate in flash (UiLogo.c): 16 KB on the heap while the
    // page is open, ~11 KB of inflate state on top while it unpacks. No memory = the
    // credits without the logo.
    uint8_t* logo = (uint8_t*)tryMalloc(UI_LOGO_W * UI_LOGO_H);
    if (logo) {
        bool ok = false;
        if (tinfl_decompressor* d = (tinfl_decompressor*)tryMalloc(sizeof(tinfl_decompressor))) {
            tinfl_init(d);
            size_t in = UI_LOGO_ZLEN, out = UI_LOGO_W * UI_LOGO_H;
            ok = tinfl_decompress(d, ui_logo128_z, &in, logo, logo, &out,
                                  TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) == TINFL_STATUS_DONE
                 && out == UI_LOGO_W * UI_LOGO_H;
            free(d);
        }
        if (!ok) { free(logo); logo = nullptr; }
    }

    // content = logo bands + one blank row + the credits lines, all in lh rows
    const int MAXL = 64;
    const char* ls[MAXL];
    uint16_t ll[MAXL];
    int nlines = 0;
    for (const char* p = TXT_HELP_ABOUT_BODY; *p && nlines < MAXL; ) {
        ls[nlines] = p;
        const char* e = p;
        while (*e && *e != '\n') e++;
        ll[nlines++] = (uint16_t)(e - p);
        p = *e ? e + 1 : e;
    }
    const int logoRows = logo ? (UI_LOGO_H + lh - 1) / lh : 0;   // 128 px -> 11 bands
    const int totalRows = logoRows + 1 + nlines;
    const int body_y = iy + hdr_h;
    const int rows = (fy - body_y) / lh;
    int top = 0;
    const int maxTop = totalRows > rows ? totalRows - rows : 0;
    const int bx = (Sf.w - UI_LOGO_W) / 2;

    auto drawContent = [&]() {
        for (int r = 0; r < rows; r++) {
            const int y = body_y + r * lh;
            fill(ix, y, iw, lh, C_PANEL);
            const int cr = top + r;
            if (cr < logoRows) {                          // one 12-px logo band
                const int y0 = cr * lh;
                const int y1 = (y0 + lh) < UI_LOGO_H ? (y0 + lh) : UI_LOGO_H;
                // dotFast takes framebuffer coordinates: add the surface's window
                // offset (the 800x600 x3 / 1024x768 x4 window sits inside the fb).
                for (int yy = y0; yy < y1; yy++)
                    for (int x = 0; x < UI_LOGO_W; x++)
                        VIDEO::vga.dotFast(Sf.fbx + bx + x, Sf.oy + y + (yy - y0),
                                           ui_logo_slot(logo[x + yy * UI_LOGO_W]));
            } else if (cr >= logoRows + 1) {              // a credits line
                const int li = cr - logoRows - 1;
                if (li < nlines)
                    uiMarkupLine(ix + pad, y + 1, iw - 2 * pad, ls[li], ll[li]);
            }
        }
    };
    drawContent();

    auto kbd = ESPectrum::PS2Controller.keyboard();
    { fabgl::VirtualKeyItem d; while (kbd->virtualKeyAvailable()) kbd->getNextVirtualKey(&d); }
    fabgl::VirtualKeyItem k;
    while (1) {
        if (!kbd->virtualKeyAvailable()) { uiIdle(); continue; }
        if (!ESPectrum::readKbd(&k) || !k.down) continue;
        int nt = top;
        switch (k.vk) {
            case fabgl::VK_MENU_UP:    nt = top - 1; break;
            case fabgl::VK_MENU_DOWN:  nt = top + 1; break;
            case fabgl::VK_PAGEUP:     nt = top - rows; break;
            case fabgl::VK_PAGEDOWN:   nt = top + rows; break;
            case fabgl::VK_MENU_HOME:
            case fabgl::VK_HOME:       nt = 0; break;
            case fabgl::VK_END:        nt = maxTop; break;
            case fabgl::VK_MENU_ENTER:
            case fabgl::VK_ESCAPE: case fabgl::VK_F1:
            case fabgl::VK_MENU_LEFT:
                OSD::clickNoPause();
                free(logo);
                return;
            default: break;
        }
        if (nt < 0) nt = 0;
        if (nt > maxTop) nt = maxTop;
        if (nt != top) { top = nt; drawContent(); OSD::clickNoPause(); }
    }
}

void act_helpAbout() {
    if (Sf.ds80) { uiTextPage(TXT_HELP_ABOUT, TXT_HELP_ABOUT_BODY); return; }
    uiAboutPage();
}

void act_helpRemapInfo() {
    OSD::showTextDialog(TXT_HELP_REMAP, TXT_HELP_REMAP_BODY);
}

// ── Additional hardware ────────────────────────────────────────────────────────
// LED legend in the new chrome: the sprites are LED::drawGlyph's own 8x8 bitmaps
// (drawn with palette indices, so ours work), two columns of "glyph + label".
// Works in DS80 too: the sprites go through LED::drawGlyph → dotFast, which in DS80
// maps the colour byte via ds80_color_lut = profi_pair_lookup[c][c] — and that LUT is
// rebuilt by applyUiDS80Palette, so our palette indices resolve to OUR colours. No
// free pair is needed (the earlier note claiming otherwise was wrong); the only real
// difference is that dotFast addresses the framebuffer in BYTES, i.e. half a logical
// DS80 pixel column, so the glyph x is halved below — which also renders it 2 px per
// pixel, matching the 2x horizontal glyph scale the DS80 text uses.
void act_ledLegend() {

    struct Entry { LED::Id id; const char* label; };
    static const Entry entries[] = {
        { LED::TAPE,       "Tape (EAR)"     },
        { LED::FDD,        "Floppy/TR-DOS"  },
        { LED::SD,         "SD (DivMMC/NGS)" },
        { LED::ZCTRL,      "Z-Controller"   },
        { LED::IDE,        "IDE/HDD"        },
        { LED::BEEPER,     "Beeper"         },
        { LED::AY,         "AY-3-8912"      },
        { LED::COVOX,      "Covox DAC"      },
        { LED::SAA,        "SAA1099"        },
        { LED::MIDI,       "MIDI"           },
        { LED::GS,         "General Sound"  },
        { LED::ULAPLUS,    "ULA+"           },
        { LED::TIMEX,      "Timex SCLD"     },
        { LED::GIGASCREEN, "Gigascreen"     },
        { LED::RAM,        "RAM paging"     },
        { LED::DMA,        "Z80 DMA"        },
        { LED::KEMPJOY,    "Kempston joy"   },
        { LED::KEMPMOUSE,  "Kempston mouse" },
        { LED::NET,        "Network (ZiFi)" },
    };
    static constexpr int N = (int)(sizeof(entries) / sizeof(entries[0]));

    gfxResumePalette();
    const int sc  = Sf.glyphScale;
    const int margin = 2 * sc;
    const int ix = margin + sc, iy = 3;
    const int iw = Sf.w - 2 * ix, ih = Sf.h - iy - 3;
    const int hdr_h = UI_FONT_H + 6, foot_h = UI_FONT_H + 4;
    const int pad = 2 * sc;
    const int lh  = UI_FONT_H + 2;

    fill(0, 0, Sf.w, Sf.h, C_BG);
    roundRect(margin, iy - 1, Sf.w - 2 * margin, ih + 2, 4, C_SEP, C_PANEL);
    fill(ix, iy, iw, hdr_h, C_PANEL);
    rainbow(ix + pad, iy + 3);
    text(ix + pad + rainbowW() + 2 * pad, iy + 4, TXT_HW_LEGEND, C_WHITE);
    hline(ix, iy + hdr_h - 1, iw, C_SEP);
    const int fy = iy + ih - foot_h;
    fill(ix, fy, iw, foot_h, C_FOOT_BG);
    hline(ix, fy, iw, C_SEP);
    text(ix + pad, fy + 3, "Esc Close", C_TEXT_DIM);
    roundRectBorder(margin, iy - 1, Sf.w - 2 * margin, ih + 2, 4, C_SEP, C_BG);

    // Two columns so all 19 entries fit without scrolling.
    const int body_y = iy + hdr_h + 2;
    const int rows = (fy - body_y) / lh;
    const int perCol = (N + 1) / 2;
    const int colw = iw / 2;
    // LED::drawGlyph takes palette bytes: hand it ours (the sprites are 8x8 and
    // drawn via dotFast, so they land in the framebuffer like any other pixel).
    const uint8_t fg = uiPaletteSlot(C_ACCENT), bg = uiPaletteSlot(C_PANEL);
    // Colour icons: their accents (ZX colours) as the nearest menu colours — the ZX
    // palette itself is not ours to use here (DS80 rebuilds the LUT for the UI block).
    uint8_t acc[16];
    for (int k = 0; k < 16; k++) acc[k] = uiPaletteSlot(C_TEXT);          // white & the rest
    acc[14] = uiPaletteSlot(C_ICON_Y);                                     // gold
    acc[13] = uiPaletteSlot(C_ICON_C);                                     // cyan
    acc[10] = acc[11] = uiPaletteSlot(C_ICON_R);                           // red, magenta
    const uint8_t blk = uiPaletteSlot(C_BG);
    for (int i = 0; i < N; i++) {
        const int col = i / perCol, r = i % perCol;
        if (r >= rows) continue;
        const int x = ix + pad + col * colw;
        const int y = body_y + r * lh;
        LED::drawLegendIcon(entries[i].id, Sf.ds80 ? (x >> 1) : x, y + 1, fg, blk, acc, bg);
        textClip(x + 10 * sc, y + 1, colw - 12 * sc, entries[i].label, C_TEXT);
    }

    {
        auto kbd = ESPectrum::PS2Controller.keyboard();
        fabgl::VirtualKeyItem d;
        while (kbd->virtualKeyAvailable()) kbd->getNextVirtualKey(&d);
    }
    uiWaitPageClose();
}

// ── Joystick / hot keys ────────────────────────────────────────────────────────
// The pad map is a page of the new UI (spatial layout + JoyTest preserved). It needs
// 310 glyph-scaled px of width, which every supported mode has — the full-framebuffer
// DS80 surface (640 logical, scale 2 -> needs 620) included.
void act_joyDialog() { joyMappingPage(); }
// ── hot keys as a level ────────────────────────────────────────────────────────
// The classic dialog was a menuRun list with the same three verbs; the capture
// loop itself (allowed keys, modifiers, duplicate check) is shared verbatim via
// OSD's hotkeyCapture().
void hotkeys_build(DynRows& d) {
    for (int i = 0; i < Config::HK_COUNT && i < NM_DYN_MAX_ROWS; i++)
        if (i != Config::HK_UNUSED_17 && i != Config::HK_UNUSED_24 && i != Config::HK_UNUSED_25)
            d.add(::hotkeyRowDesc(i), ::hotkeyRowBinding(i), i, ::hotkeyReadonly(i));
}

void hotkeys_key(int32_t idx, uint8_t key) {
    const int i = (int)idx;
    if (key == 6) {                             // F6: restore every default
        if (!uiConfirm("Reset all hot keys to defaults?")) return;
        Config::initHotkeys();
        Config::save();
        return;
    }
    // Read-only rows are dimmed by the builder, so the nav never sends Enter/F8
    // for them — but a stale pool could, so keep the guard.
    if (::hotkeyReadonly(i)) return;
    if (key == 8) {                             // F8: clear this binding
        Config::hotkeys[i] = { (uint16_t)fabgl::VK_NONE, false, false };
        Config::save();
        return;
    }
    if (key != 0) return;
    uiOsdMsg("Press a key...  (Esc cancels)", LEVEL_INFO, 0);
    if (::hotkeyCapture(i)) Config::save();
}

// ── Audio: MIDI instrument set (GM.DLS bank picker) ────────────────────────────
// Row 0 converts a .dls from the card into a <stem>.bin bank in CONFIG_DIR (progress
// in the footer status line); rows 1..n are the banks scanBanks() finds. A pick is
// TENTATIVE, exactly as in the classic wizard (OSDMain.cpp:12850): committed when it
// applies live or the user confirms the install-on-reboot, reverted otherwise.
void midi_buildBanks(DynRows& d) {
#if GM_BANK_BUILTIN
    // 16 MB image: the GM.DLS bank inside the firmware, played from flash. An empty
    // Config::midi_bank means this one; an SD bank below loads into PSRAM as before.
    d.add("Built-in GM.DLS", Config::midi_bank.empty() ? "current" : nullptr, -1, false);
    if (!FileUtils::fsMount) return;
#endif
    d.add(TXT_MIDI_CONVERT, nullptr, 0, false);
    std::vector<std::string> paths, names;
    const size_t n = MidiSynth::scanBanks(paths, names);
    for (size_t i = 0; i < n && d.n < NM_DYN_MAX_ROWS; i++)
        d.add(names[i].c_str(),
              Config::midi_bank == paths[i] ? "current" : nullptr,
              (int32_t)(i + 1), false);
}

void midi_keyBanks(int32_t tag, uint8_t key) {
    if (key != 0) return;
    const string prevBank = Config::midi_bank;
#if GM_BANK_BUILTIN
    if (tag == -1) {
        Config::midi_bank.clear();
        if (MidiSynth::applyBankLive()) {
            if (prevBank != Config::midi_bank) Config::save();
            uiToast(MSG_MIDI_BANK_OK, false, 2000);
        } else {
            Config::midi_bank = prevBank;
            MidiSynth::init();
            uiToast("Built-in bank unavailable", true, 3000);
        }
        return;
    }
#endif
    if (tag == 0) {
        const string pick = browseFile(FileUtils::DLS_Path, TXT_MIDI_DLS_PICK, DISK_DLSFILE);
        if (pick.empty()) return;
        const string outBin =
            OSD::convertDlsToBank(FileUtils::DLS_Path + pick.substr(1));
        if (outBin.empty()) return;             // failed / too big — already reported
        Config::midi_bank = outBin;             // tentative
    } else {
        std::vector<std::string> paths, names;
        const size_t n = MidiSynth::scanBanks(paths, names);
        if (tag < 1 || (size_t)tag > n) return;
        Config::midi_bank = paths[tag - 1];     // tentative
    }

    if (!MidiSynth::sdBankAvailable()) {
        Config::midi_bank = prevBank;
        uiToast("No DLS bank on SD", true, 3000);
    } else if (MidiSynth::applyBankLive()) {
        // Loaded into PSRAM live: no reboot.
        Config::save();
        uiToast(MSG_MIDI_BANK_OK, false, 2000);
    } else {
        // No butter PSRAM, or the arena cannot hold it: revert + rebind the old one.
        Config::midi_bank = prevBank;
        MidiSynth::init();
        uiToast(MidiSynth::maxBankBytes() ? "DLS bank does not fit PSRAM"
                                          : "DLS bank needs PSRAM", true, 3000);
    }
}

// ── Devices ────────────────────────────────────────────────────────────────────
// IDE/HDD is flat rows now: the scheme is a staged radio in the tree and the two
// slots are a dynamic level like esxDOS's (same DiskSlots primitives, same verbs).
// Only the create-image wizard stays modal.
void act_ideCreate() { ::ideCreateImage(); }
void act_mdvCreate() { ::mdvCreateCart(); }
void act_p3Create()  { ::plus3CreateImage(); }

// Both collapsed rows below ("My settings", "Quick slots") are 11 glyphs against a
// ~24-glyph pane, so their value column has about 12 to live in. A value is clipped
// HERE rather than by the renderer, which would clip the label instead — and a row
// whose own name is missing says nothing at all.
#define ROW_VALUE_CAP 12
static void capRowValue(char* buf) {
    if (strlen(buf) <= ROW_VALUE_CAP) return;
    buf[ROW_VALUE_CAP - 2] = buf[ROW_VALUE_CAP - 1] = '.';
    buf[ROW_VALUE_CAP] = '\0';
}

// ── fast snapshots ─────────────────────────────────────────────────────────────
// The 40 slots as ONE K_PICK list in the right pane of Snapshots, with the verbs
// on the function keys — the config-profile shape (see "config profiles" below),
// for the same reason: Save and Load as two levels of the same 40 slots said one
// thing twice. Primitives live in OSDMain.cpp (getSlotName/persistSaveNamed/...),
// shared with the classic hotkey paths so both stay in step.
//
// Enter is whichever verb the user arrived with: F4 from the game means "save",
// F3 and the menu row mean "load". That is not a mode for its own sake — a slot
// LOAD asks nothing and replaces the running machine, so "F4, pick a slot, Enter"
// must not throw the session away. The footer says which, every time.

#define SNAP_LBL_LEN 20                 // the right pane shows ~15 glyphs
struct SnapRows {
    Option opts[NM_DYN_MAX_ROWS];
    char   lbl[NM_DYN_MAX_ROWS][SNAP_LBL_LEN];
};
static SnapRows* s_snap = nullptr;
static bool      s_snap_valid = false;
static bool      s_snap_enter_saves = false;

extern "C" size_t getLargestAllocatable(void);

// The footer line, and the only place the list's verbs are written down. Mutable
// on purpose: the node points at it and the entry key decides what Enter does.
Option persist_foot[1] = {{ SYM_ENTER " Load  F4 Save  F5 Conv  F6 Name  F8 Del", 0, nullptr }};

static void snapInvalidate() { s_snap_valid = false; }

// Called by the F3/F4 hot keys before the menu opens, and by the menu session
// itself (which is the "load" default).
void persistEnterVerb(bool save) {
    s_snap_enter_saves = save;
    persist_foot[0].label = save ? SYM_ENTER " Save  F3 Load  F5 Conv  F6 Name  F8 Del"
                                 : SYM_ENTER " Load  F4 Save  F5 Conv  F6 Name  F8 Del";
}

void snapSessionBegin() { s_snap_valid = false; }

void snapSessionEnd() {
    free(s_snap);
    s_snap = nullptr;
    s_snap_valid = false;
}

const Option* persist_rows(uint8_t& cnt) {
    if (!s_snap) {
        if (getLargestAllocatable() > sizeof(SnapRows) + 2048)
            s_snap = (SnapRows*)malloc(sizeof(SnapRows));
        if (!s_snap) { cnt = 0; return nullptr; }
        s_snap_valid = false;
    }
    cnt = NM_DYN_MAX_ROWS;
    if (s_snap_valid) return s_snap->opts;
    for (uint8_t i = 1; i <= NM_DYN_MAX_ROWS; i++) {
        const string name = getSlotName(i);
        char* lbl = s_snap->lbl[i - 1];
        if (name.empty())
            snprintf(lbl, SNAP_LBL_LEN, "#%02u", i);
        else
            snprintf(lbl, SNAP_LBL_LEN, "#%02u %s", i,
                     name == "\x01" ? TXT_SLOT_NONAME : name.c_str());
        s_snap->opts[i - 1] = { lbl, (int32_t)i, nullptr };
    }
    s_snap_valid = true;
    return s_snap->opts;
}

// The row shows the slot the hot keys would act on — Alt+F3/Alt+F4 save and load
// it with no dialog at all, so it is worth seeing from outside the list.
static char s_snap_vlabel[NM_DYN_VALUE_LEN];
static int  s_snap_vlabel_slot = -1;

const char* persist_vlabel() {
    const uint8_t slot = Config::persist_slot;
    if (!slot) return nullptr;
    if (!s_snap_valid) s_snap_vlabel_slot = -1;      // a rename may have changed it
    if (s_snap_vlabel_slot != (int)slot) {
        const string name = getSlotName(slot);
        snprintf(s_snap_vlabel, sizeof(s_snap_vlabel), "#%02u %s", slot,
                 name.empty() ? "-" : (name == "\x01" ? TXT_SLOT_NONAME : name.c_str()));
        capRowValue(s_snap_vlabel);
        s_snap_vlabel_slot = slot;
    }
    return s_snap_vlabel;
}

void persist_key(int32_t tag, uint8_t key) {
    const uint8_t slot = (uint8_t)tag;
    if (key == 0) key = s_snap_enter_saves ? 4 : 3;  // Enter = the verb we came with
    const string name = getSlotName(slot);
    const bool empty = name.empty();

    if (key == 5) {                                  // F5 convert to sna/z80/szx
        if (empty) { uiToast(TXT_MSG_SLOT_EMPTY, true, 1200); return; }
        char fn[48];
        snprintf(fn, sizeof(fn), DISK_PSNA_DIR "/" DISK_PSNA_FILE "%u.pss", slot);
        string src = fn;
        FILINFO fi;
        const bool legacy = f_stat(src.c_str(), &fi) != FR_OK;
        if (legacy) {
            snprintf(fn, sizeof(fn), DISK_PSNA_DIR "/" DISK_PSNA_FILE "%u.sna", slot);
            src = fn;
        }
        char base[16];
        snprintf(base, sizeof(base), "slot%02u", slot);
        convertSnapshot(src, name == "\x01" ? string(base) : name, legacy);
        return;
    }
    if (key == 6) {                                  // F6 rename
        if (empty) return;
        string nn = (name == "\x01") ? "" : name;
        if (uiPrompt(TXT_SLOT_NAME, nn, 40)) { persistSetName(slot, nn); snapInvalidate(); }
        return;
    }
    if (key == 8) {                                  // F8 remove
        if (empty) return;
        char q[64];
        snprintf(q, sizeof(q), "Remove snapshot #%02u ?", slot);
        if (uiConfirm(q)) { persistDelete(slot); snapInvalidate(); }
        return;
    }
    if (key == 4) {                                  // F4 save here
        Config::persist_slot = slot;
        string nm_ = name;
        if (!empty) {                                // occupied: confirm the overwrite
            // Yes by default here, against uiConfirm's usual rule that Enter must
            // not destroy: the user arrived saying "save to THIS slot", so
            // overwriting it is the answer they have already given. F8 Remove keeps
            // the No default — there the destruction IS the question.
            if (!uiConfirm(TXT_DLG_SLOT_OVER, nullptr, /*default_yes=*/true)) return;
            if (nm_ == "\x01") nm_.clear();
        } else {                                     // empty: offer the tape/disk name
            nm_ = getDefaultSnapshotName();
            if (!uiPrompt(TXT_SLOT_NAME, nm_, 40)) return;
        }
        uiBusy(TXT_MSG_SAVING_SNAP);
        snapInvalidate();
        if (persistSaveNamed(slot, nm_)) requestClose();
        else uiToast(TXT_MSG_SNAP_SAVE_ERR, true, 2000);
        return;
    }
    if (key != 3) return;                            // F3 load
    if (empty) { uiToast(TXT_MSG_SLOT_EMPTY, true, 1200); return; }
    Config::persist_slot = slot;
    uiBusy(TXT_MSG_LOADING);
    if (persistLoad(slot)) {
        Stage::invalidate(SET_NONE);                 // the snapshot may switch the machine
        requestClose();
    }
}

// Menu > Browser: the F5 file manager. It runs after the menu closes (as from the
// hot key), not nested in it: its launches reset machines and open their own menus.
void act_browser() {
    if (!FileUtils::fsMount) return;
    requestBrowserAfterClose();
}

// Snapshots > Load from file: the F2 flow, and the F2 hot key runs this very
// function — it was a hot key with no menu row of its own, which is how it went
// missing when the classic cascade was deleted.
void loadSnapshotFile() {
    if (!FileUtils::fsMount) return;
    string mFile = nm::browseFile(FileUtils::SNA_Path, MENU_SNA_TITLE, DISK_SNAFILE);
    if (mFile == "") return;
    Config::save();
    mFile.erase(0, 1);
    string fname = FileUtils::SNA_Path + mFile;
    if (FileUtils::getLCaseExt(fname) == "zip") {
        string zipFname = ZipExtract::extract(fname, DISK_SNAFILE);
        if (zipFname.empty())      { OSD::osdCenteredMsg(ZipExtract::errMsg(), LEVEL_WARN); return; }
        else if (zipFname == "\x1b") return;          // the user backed out of the archive
        fname = zipFname;
    }
    // The classic box, not uiToast: the F2 hot key runs this with no menu session
    // around it (browseFile owns and closes its own), so there is no chrome to draw
    // a toast into. From the menu, runModal repaints over it on the way back.
    if (!LoadSnapshot(fname, A_NONE, R_NONE)) {
        if (!snapshotLoadReported())   // the loader already named the reason
            OSD::osdCenteredMsg(OSD_PSNA_LOAD_ERR, LEVEL_WARN);
        return;
    }
    // An RZX is a replay, not a machine to resume at the next boot.
    Config::ram_file = FileUtils::hasRZXextension(fname) ? NO_RAM_FILE : fname;
    Config::last_ram_file = fname;
    requestClose();               // no-op outside a menu session
}

// ── snapshot conversion (.pss -> .szx / .z80 / .sna) ──────────────────────────
// ASCII letters, digits, '-' and '_' only (spaces become '_'): the file may well be
// copied to a PC or another emulator, so nothing that needs an LFN code page.
static string exportSafeName(const string& in) {
    string out;
    for (char c : in) {
        if (isalnum((unsigned char)c) || c == '-' || c == '_') out += c;
        else if (c == ' ' || c == '.') out += '_';
        if (out.size() >= 32) break;
    }
    return out.empty() ? string("snapshot") : out;
}

void convertSnapshot(const string& src, const string& baseName, bool legacySna) {
    uint8_t fm = Pss::EX_SNA;
    if (!legacySna) {
        ArchIdx a; RomsetIdx r;
        if (!Pss::readMachine(src, a, r)) { uiToast("Damaged snapshot", true, 2000); return; }
        fm = Pss::exportFormats(a, r);
        if (!fm) {
            const string m = string(" No export format for ") + archToStr(a) + " ";
            uiToast(m.c_str(), true, 2000);
            return;
        }
    }
    // .szx first: it keeps the most.
    const char* items[3]; Pss::ExportFmt fmts[3]; const char* exts[3];
    int n = 0;
    if (fm & Pss::EX_SZX) { items[n] = ".szx  (keeps the most)"; fmts[n] = Pss::EX_SZX; exts[n++] = ".szx"; }
    if (fm & Pss::EX_Z80) { items[n] = ".z80";                   fmts[n] = Pss::EX_Z80; exts[n++] = ".z80"; }
    if (fm & Pss::EX_SNA) { items[n] = legacySna ? ".sna  (copy)" : ".sna";
                            fmts[n] = Pss::EX_SNA; exts[n++] = ".sna"; }
    const int k = uiPickList("Convert to", items, n, 0);
    if (k < 0) return;

    string dir = OSD::chooseFolder(Config::snap_export_dir);
    if (dir.empty()) return;
    string nm_ = exportSafeName(baseName);
    if (!uiPrompt("File name", nm_, 32)) return;
    nm_ = exportSafeName(nm_);
    const string file = nm_ + exts[k];
    const string dst = dir + (dir.back() == '/' ? "" : "/") + file;
    FILINFO fi;
    if (f_stat(dst.c_str(), &fi) == FR_OK) {
        const string q = "Overwrite\n" + file + " ?";
        if (!uiConfirm(q.c_str())) return;
    }

    uiBusy("Converting...");
    string dropped, err;
    const bool ok = legacySna ? Pss::copyFile(src, dst)
                              : Pss::exportTo(src, dst, fmts[k], dropped, err);
    if (!ok) {
        const string m = "Convert failed:\n" + (err.empty() ? string("write error") : err);
        uiToast(m.c_str(), true, 0);
        return;
    }
    Config::snap_export_dir = dir;
    Config::save();
    string m = "Saved " + file;
    if (!dropped.empty()) m += "\nNot carried:\n" + dropped;
    uiToast(m.c_str(), false, 0);
}

// ── RZX playback ───────────────────────────────────────────────────────────────
// The row exists only while a recording plays (p_rzxPlaying). Stopping keeps
// the machine exactly where the replay left it — "continue from here".
void act_rzxStop() {
    Rzx::stop(" RZX: stopped ");
    requestClose();
}
const char* vl_rzx() {
    static char buf[24];
    snprintf(buf, sizeof buf, "%u/%u", (unsigned)Rzx::framesPlayed(), (unsigned)Rzx::framesTotal());
    return buf;
}

// ── firmware / ROM replacement ─────────────────────────────────────────────────
void act_updateFirmware() {
    if (!uiConfirm(TXT_DLG_BOOTSEL)) return;
    reset_usb_boot(0, 0);          // never returns: the board reappears as a USB drive
    while (1);
}

#if TFT
#include "drivers/st7789/st7789.h"     // TFT_BRIGHTNESS_MAX
void act_tftDefaults() {
    // Staged like any edit, so it is undone by Esc and asks for the reboot once, with
    // the rest of the commit. The landscape bit is re-asserted by every TFT setter.
    Stage::set(SET_TFT_INVERT, 0);
    Stage::set(SET_TFT_BGR,    1);
    Stage::set(SET_TFT_FLIP_X, 0);
    Stage::set(SET_TFT_FLIP_Y, 0);
    Stage::set(SET_TFT_BRIGHT, TFT_BRIGHTNESS_MAX);
    uiToast(TXT_TFT_DEFAULTS, false, 1200);
}
#endif

// `slot` is the arch index OSD::updateROM expects (the classic menu derived it from the
// row position, opt2 - 1). Body lifted from OSDMain.cpp:5974.
void act_replaceRom(int32_t slot) {
    string mFile = nm::browseFile(FileUtils::ROM_Path, TXT_ROM_PICK, DISK_ROMFILE);
    if (mFile.empty()) return;
    mFile.erase(0, 1);
    string fname = FileUtils::ROM_Path + mFile;
    // ALF cartridges (and ROMs) ship zipped (zxbyte.org) — extract the .rom/.bin inside
    // before flashing.
    if (FileUtils::getLCaseExt(fname) == "zip") {
        string zf = ZipExtract::extract(fname, DISK_ROMFILE);
        if (zf.empty()) { uiToast(TXT_MSG_ZIP_ERR, true, 1500); return; }
        if (zf == "\x1b") return;
        fname = zf;
    }
    // .dck shares this picker's extension list with the ALF/.rom images, but a DOCK
    // cartridge is mounted, not flashed — say so instead of failing on its size.
    if (FileUtils::getLCaseExt(fname) == "dck") {
        uiToast(TXT_DCK_NOT_ROM, true, 2000);
        return;
    }
    if (OSD::updateROM(fname, (uint8_t)slot)) requestClose();
}

// ── Timex DOCK cartridge ───────────────────────────────────────────────────────
// Insert = mount the .dck and restart the machine on it; the TC2068's own HOME ROM
// finds the LROS/AROS header in the cartridge and starts it, so there is nothing
// else to "run". Eject is the same in reverse — a machine with an empty slot boots
// its own BASIC.
void act_dckInsert() {
    string mFile = nm::browseFile(FileUtils::ROM_Path, TXT_DCK_PICK, DISK_ROMFILE);
    if (mFile.empty()) return;
    string fname = FileUtils::ROM_Path + mFile.substr(1);
    if (FileUtils::getLCaseExt(fname) == "zip") {
        string zf = ZipExtract::extract(fname, DISK_ROMFILE);
        if (zf.empty()) { uiToast(TXT_MSG_ZIP_ERR, true, 1500); return; }
        if (zf == "\x1b") return;
        fname = zf;
    }
    Config::save();          // the remembered browse path
    if (OSD::loadDckCart(fname)) requestClose();
}

void act_dckEject() {
    if (!Timex::dckMounted()) { uiToast(TXT_DCK_NONE, false, 1200); return; }
    Timex::ejectDck();
    Config::dckCartPath = "";
    Config::save();
    ESPectrum::reset();      // the machine has to come back up without the cartridge
    uiToast(TXT_DCK_EJECTED, false, 1200);
    requestClose();
}

// ZX Interface 2: a 16 KB .rom replaces the 48K ROM; the machine restarts on it.
void act_if2Insert() {
    string mFile = nm::browseFile(FileUtils::ROM_Path, TXT_IF2_PICK, DISK_ROMFILE);
    if (mFile.empty()) return;
    string fname = FileUtils::ROM_Path + mFile.substr(1);
    if (FileUtils::getLCaseExt(fname) == "zip") {
        string zf = ZipExtract::extract(fname, DISK_ROMFILE);
        if (zf.empty()) { uiToast(TXT_MSG_ZIP_ERR, true, 1500); return; }
        if (zf == "\x1b") return;
        fname = zf;
    }
    Config::save();          // the remembered browse path
    if (If2::insert(fname)) requestClose();
}

void act_if2Eject() {
    if (!If2::present()) { uiToast(TXT_DCK_NONE, false, 1200); return; }
    If2::eject(true);        // the 48K ROM back, machine restarted
    uiToast(TXT_DCK_EJECTED, false, 1200);
    requestClose();
}

// ── Debug ──────────────────────────────────────────────────────────────────────
void act_debugDialog() { OSD::osdDebug(); }

// Debug > Config folders. Two levels of the ordinary F5 browser: a chooser listing
// the only two directories the firmware owns on the card, then that folder browsed
// with the housekeeping verbs (F1 info, F6 rename, F7 new dir, F8 delete) and
// nothing else — there is nothing runnable down there, so Enter on a file does not
// pick it. CONFIG_DIR is unreachable from the normal browser (it skips every
// dot-entry), which is why this exists at all.
//
// The browse is ROOTED at the chosen folder: walking up out of it would land in the
// rest of the card and make the chooser pointless, so ".." at the top comes back
// here instead (the same contract the F5 "Open from" level uses).
void act_configFolders() {
    static const char* const kItems[] = { CONFIG_DIR, SPEC_DIR_ROOT };
    static const char* const kHints[] = { TXT_DBG_FOLDERS_CFG, TXT_DBG_FOLDERS_USR };
    // Where each folder was left, so a second visit reopens where it closed.
    static string dirs[2] = { CONFIG_DIR "/", SPEC_DIR_ROOT "/" };

    int sel = 0;
    while (1) {
        sel = nm::browseLocations(kItems, kHints, 2, sel,
                                  TXT_DBG_FOLDERS, TXT_DBG_FOLDERS_BAR);
        if (sel < 0) return;                       // Esc at the chooser closes
        const string root = string(kItems[sel]) + "/";
        // A card that never ran this firmware (or a folder deleted from here) has
        // neither; without this the browser would fall back to its own root anyway,
        // but an empty folder is the honest answer.
        FileUtils::mkdirParents(kItems[sel]);
        const bool prevRootParent = OSD::fd_root_parent;
        OSD::fd_root_parent = true;                // ".." at the root returns here
        const string r = nm::browseFile(dirs[sel], TXT_DBG_FOLDERS, DISK_CFGFILE,
                                        root.c_str());
        OSD::fd_root_parent = prevRootParent;
        if (r != "\x02UP") return;                 // Esc closes the whole flow
    }
}

// "12345" decimal, or hex with a '#', '$' or '0x' prefix.
static bool pokeParseNum(const string& s, uint32_t& out) {
    const char* p = s.c_str();
    int base = 10;
    if (*p == '#' || *p == '$') { base = 16; p++; }
    else if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
    if (!*p) return false;
    char* end = nullptr;
    out = strtoul(p, &end, base);
    return end && !*end;
}

// Input poke = the classic POKE: the address the Z80 sees through the current
// paging, DECIMAL by default (cheat lists are "POKE 35899,0"), #hex for hackers.
// One poke per invocation, closed by a visible confirmation — a next poke is one
// Enter away (the menu stays on the row). Direct bank editing is NOT here — the
// Debugger does it properly (Pages maps any bank, Memory edits bytes inline).
void act_debugPoke() {
    char buf[48];
    string addrs;
    uint32_t addr;
    while (1) {                              // re-ask until valid; Esc leaves
        if (!uiPrompt("POKE address  (dec, #hex)", addrs, 6)) return;
        if (pokeParseNum(addrs, addr) && addr <= 0xFFFF) break;
        ::flushKbd();   // a held Enter's auto-repeat must not blink the box away
        uiToast("Address: 0-65535 or #0000-#FFFF", true, 0);   // key-dismissed
    }
    // Prefill with the byte currently there, decimal like the input.
    snprintf(buf, sizeof(buf), "%u", (unsigned)MemESP::readbyte((uint16_t)addr));
    string vals = buf;
    uint32_t v;
    while (1) {
        if (!uiPrompt("Value  (dec, #hex)", vals, 4)) return;
        if (pokeParseNum(vals, v) && v <= 0xFF) break;
        ::flushKbd();
        uiToast("Value: 0-255 or #00-#FF", true, 0);
    }
    // Through the paging layer, like the Debugger's inline byte editor —
    // ROM-area writes are its business to refuse.
    MemESP::writebyte((uint16_t)addr, (uint8_t)v);
    // Read back so the confirmation states what actually landed (a ROM-area
    // poke is silently refused by the paging layer — show the truth).
    const uint8_t now = MemESP::readbyte((uint16_t)addr);
    if (now == (uint8_t)v)
        snprintf(buf, sizeof(buf), "Poked %u (#%04X) = %u",
                 (unsigned)addr, (unsigned)addr, (unsigned)v);
    else
        snprintf(buf, sizeof(buf), "Not written (ROM?)  %u (#%04X) = %u",
                 (unsigned)addr, (unsigned)addr, (unsigned)now);
    ::flushKbd();
    uiToast(buf, now == (uint8_t)v ? false : true, 0);   // waits for a key
}

// ── Storage ────────────────────────────────────────────────────────────────────
// Mounting media and starting/stopping the tape are actions: they touch devices, not
// settings, so they take effect immediately and are never staged.

void act_tapeSelect() {
    string mFile = nm::browseFile(FileUtils::TAP_Path, TXT_TAPE_PICK, DISK_TAPFILE);
    if (mFile.empty()) return;

    string fname = FileUtils::TAP_Path + mFile.substr(1);
    if (FileUtils::getLCaseExt(fname) == "zip") {
        string zipFname = ZipExtract::extract(fname, DISK_TAPFILE);
        if (zipFname.empty()) { uiToast(TXT_MSG_ZIP_ERR, true, 1500); return; }
        if (zipFname == "\x1b") return;                    // user cancelled the extraction
        fname = zipFname;
        const string zipBase = fname.substr(fname.rfind('/') + 1);
        mFile = mFile.substr(0, 1) + zipBase;
        FileUtils::TAP_Path = "/tmp/";
    }
    Config::save();          // the remembered path, exactly as the classic handler does

    // Auto-start off: force the "L" (load-only) key so flashload never runs the program
    // and we land at BASIC — same as the F5 file manager.
    if (!Config::tape_autostart && !mFile.empty()) mFile[0] = 'L';
    Tape::LoadTape(mFile);
    // Auto-start presses Play after a manual mount, but not with flashload on: there the
    // loader already ran the program during LoadTape.
    // ...and where no fast path exists at all (Tape::flashloadAvailable) the tape
    // must be PLAYED here, or it is mounted and nothing ever starts it. A machine
    // that only lacks the AUTO-RUN keeps the tape stopped — its in-ROM trap loads
    // from the file and playing would just spool past the header.
    if (Config::tape_autostart && !Tape::flashloadAvailable() &&
        Tape::tapeStatus == TAPE_STOPPED && Tape::tapeFileName != "none")
        Tape::Play();
    requestClose();
}

void act_tapePlayStop() {
    if (Tape::tapeStatus == TAPE_STOPPED) Tape::Play(); else Tape::Stop();
    requestClose();
}

// Tape block browser as a new-style on-demand list (tapes can carry hundreds of
// blocks, so rows are fetched per redraw, never held in RAM). Enter repositions
// the tape to the chosen block, exactly as the classic menuTape did.
static void tapeRowCb(int idx, char* out, size_t n) {
    string row = Tape::tapeFileType == TAPE_FTYPE_CSW ? Tape::cswBlockReadData()
               : Tape::tapeFileType == TAPE_FTYPE_EPTE ? Tape::epteBlockReadData()
                                                      : Tape::tapeBlockReadData(idx);
    while (!row.empty() && (row.back() == '\n' || row.back() == '\r')) row.pop_back();
    snprintf(out, n, "%s", row.c_str());
}

void act_tapeBrowser() {
    if (Tape::tapeFileName == "none" || Tape::tapeNumBlocks <= 0) {
        uiToast("No tape inserted", true, 1500);
        return;
    }
    const uint32_t bckPos = f_tell(&Tape::tape);
    const string title = Tape::tapeFileName.substr(0, 28);
    uint8_t fkey = 0;
    const int sel = uiPickListCb(title.c_str(), Tape::tapeNumBlocks, tapeRowCb,
                                 Tape::tapeCurBlock, 36, &fkey, 0,
                                 SYM_ENTER " Select   F8 Eject   Esc Close");
    if (sel < 0) {
        f_lseek(&Tape::tape, bckPos);           // untouched, like Esc in the classic
        return;
    }
    if (fkey == 8) {
        // Eject takes the whole tape out, so the block under the cursor is
        // irrelevant and there is no file left to restore the read position in.
        Tape::Eject();
        Config::save();                         // or the ejected tape comes back at boot
        uiToast("Tape ejected", false, 900);
        return;
    }
    if (Tape::tapeFileType == TAPE_FTYPE_CSW || Tape::tapeFileType == TAPE_FTYPE_EPTE || Tape::tapeFileType == TAPE_FTYPE_WAV) {
        // One pulse stream, one row: Enter rewinds it. The decoder keeps its own
        // read position, so the f_lseek restore above does not apply.
        if (Tape::tapeFileType == TAPE_FTYPE_CSW) Tape::CSW_RewindTo0();
        else if (Tape::tapeFileType == TAPE_FTYPE_WAV) Tape::WAV_RewindTo0();
        else Tape::EPTE_RewindTo0();
        uiToast("Tape rewound", false, 900);
        return;
    }
    if (Tape::tapeFileType == TAPE_FTYPE_TAP) Tape::CalcTapBlockPos(sel);
    else                                      Tape::CalcTZXBlockPos(sel);
}


// ── disk / image slots, as a level of this menu ────────────────────────────────
// Previously these opened OSD::diskSlotDialog — a classic popup that appeared with none
// of the menu around it and in the classic colours. The slots are now rows of a normal
// level; only the file browser behind Enter is still a modal.
//
// The per-interface primitives (count, label, contents, WP, mount, eject) are shared with
// the classic popup via DiskSlots.h, so both stay in step.

static string s_armedFile;      // "load to which slot?" — see slotsArmFile()

void slotsArmFile(const std::string& fname) { s_armedFile = fname; }

// esxDOS slots follow the STAGED interface pick, not the live one: the user
// chooses DivMMC/DivIDE and mounts the image in the same menu session — the
// path lands in Config::esxdos_hdf_image and the commit's subsystem reconcile
// brings DivMMC up with it. DiskSlots::slotCount reads live Config (right for
// the classic popup, one session behind here).
static uint8_t esxStagedSlots() {
    const int32_t v = Stage::get(SET_ESXDOS);
    return v == 1 ? 1 : v == 2 ? 2 : v == 3 ? 1 : 0;   // DivMMC: hd0; DivIDE: hd0+hd1; DivSD: the card row
}
// Same reasoning for IDE: NEMO/PROFI expose master+slave, Off exposes nothing.
static uint8_t ideStagedSlots() {
    return Stage::get(SET_IDE_SCHEME) ? 2 : 0;
}

// IDE geometry summary for the value column: CHS when known, "CD-ROM" for
// ATAPI, size in MB otherwise. A raw-SD slot has no file but does have a geometry
// (IDE::openRaw sets it from the window), so it takes the same path.
static string ideGeoText(uint8_t slot) {
    if (Config::ide_image[slot].empty() && !IDE::isRaw(slot)) return "<empty>";
    char b[NM_DYN_VALUE_LEN];
    if (IDE::isCD(slot)) {
        snprintf(b, sizeof(b), "CD %uMB",
                 (unsigned)(((uint64_t)IDE::sizeBytes(slot)) / (1024 * 1024)));
        return b;
    }
    const uint16_t C = IDE::geomC(slot), H = IDE::geomH(slot), S = IDE::geomS(slot);
    const bool over = Config::ide_chs[slot][0] && Config::ide_chs[slot][1] &&
                      Config::ide_chs[slot][2];
    if (C && H && S) snprintf(b, sizeof(b), "%u/%u/%u%s", C, H, S, over ? "" : " a");
    else             snprintf(b, sizeof(b), "%uMB",
                              (unsigned)(((uint64_t)IDE::sizeBytes(slot)) / (1024 * 1024)));
    return b;
}

// The CHS override editor (F2 on an IDE slot). Profi locks H=16/S=16 for BIOS CHS
// addressing, so only the cylinder count is editable there. Empty input = auto.
static void ideEditChs(uint8_t slot) {
    if ((Config::ide_image[slot].empty() && !IDE::isRaw(slot)) || IDE::isCD(slot)) return;
    char cur[20];
    if (IDE::scheme == IDE::PROFI) {
        snprintf(cur, sizeof(cur), "%u", IDE::geomC(slot));
        string in = cur;
        if (!uiPrompt("Cylinders (empty = auto)", in, 6, false, true)) return;
        unsigned c = 0;
        if (!in.empty() && scanUints(in.c_str(), 0, &c, 1) != 1) {
            uiToast("Cylinders: number or empty", true, 2000);
            return;
        }
        Config::ide_chs[slot][0] = (uint16_t)c;
        Config::ide_chs[slot][1] = c ? 16 : 0;
        Config::ide_chs[slot][2] = c ? 16 : 0;
    } else {
        if (Config::ide_chs[slot][0] && Config::ide_chs[slot][1] && Config::ide_chs[slot][2])
            snprintf(cur, sizeof(cur), "%u/%u/%u", Config::ide_chs[slot][0],
                     Config::ide_chs[slot][1], Config::ide_chs[slot][2]);
        else
            snprintf(cur, sizeof(cur), "%u/%u/%u", IDE::geomC(slot), IDE::geomH(slot),
                     IDE::geomS(slot));
        string in = cur;
        if (!uiPrompt("C/H/S (empty = auto)", in, 14, false, true)) return;
        unsigned v[3] = {0, 0, 0};
        if (!in.empty() && scanUints(in.c_str(), '/', v, 3) != 3) {
            uiToast("Format: C/H/S", true, 2000);
            return;
        }
        unsigned c = v[0], h = v[1], sec = v[2];
        if (!((c == 0 && h == 0 && sec == 0) ||
              (h >= 1 && h <= 16 && sec >= 1 && sec <= 63 && c >= 1))) {
            uiToast("Invalid CHS (H<=16 S<=63)", true, 2000);
            return;
        }
        Config::ide_chs[slot][0] = (uint16_t)c;
        Config::ide_chs[slot][1] = (uint16_t)h;
        Config::ide_chs[slot][2] = (uint16_t)sec;
    }
    IDE::init();
}

// ── IDE slot served off the SD card's own sectors ──────────────────────────────
// IDE::openRaw turns Config::ide_raw[slot] into a drive: the guest's LBA 0 is
// Config::ide_raw_lba[slot] on the card and the drive is ide_raw_len sectors after it
// (the same idea DivSD applies to esxDOS). It is one source of the slot, next to an
// image: Enter on the slot lists both. Two decisions live here:
//   * picking the card ALWAYS lands on read-only. Write is a separate key (F6) with its
//     own confirmation, because a raw write lands in the card's own sectors, past FatFs;
//   * the partition list saves the TYPING, which is where a raw window actually goes
//     wrong (a transposed digit hands the guest the card's own FAT).

static void ideRawToast(const char* what, uint8_t slot, bool warn) {
    char b[64];
    if (IDE::isRaw(slot))
        snprintf(b, sizeof b, "%s: %u+%u sectors", what,
                 (unsigned)IDE::rawStart(slot), (unsigned)IDE::rawSectors(slot));
    else
        snprintf(b, sizeof b, "%s: no card", what);
    uiToast(b, warn, 2500);
}

// The image path stays in Config under a raw window (IDE::init prefers the window);
// mounting an image drops the window (DiskSlots::slotMount), eject clears both.
static void ideSetRaw(uint8_t slot, uint32_t lba, uint32_t len) {
    Config::ide_raw[slot] = 1;
    Config::ide_raw_lba[slot] = lba;
    Config::ide_raw_len[slot] = len;     // IDE::openRaw clamps it to the CHS ceiling
    IDE::init();
    Config::save();
    ideRawToast("SD card read-only", slot, !IDE::isRaw(slot));
}

static void ideToggleWrite(uint8_t slot) {
    if (!Config::ide_raw[slot]) return;
    const uint8_t v = Config::ide_raw[slot] == 1 ? 2 : 1;
    // The one step that can destroy the card. Default No: Enter must not destroy.
    if (v == 2 && !uiConfirm(TXT_IDE_RAW_WARN, TXT_IDE_RAW_WARN_T)) return;
    Config::ide_raw[slot] = v;
    IDE::init();
    Config::save();
    if (v == 2) uiToast("SD card: writes go to the card!", true, 3000);
    else        ideRawToast("SD card read-only", slot, !IDE::isRaw(slot));
}

// ── A window of the card, for every interface served off it ───────────────────
// IDE slots, esxDOS (DivSD's card, DivIDE's hd0) and the Z-Controller all take the
// same thing: a start and a length in card sectors, 0/0 = the whole card. The list
// offers the four primary MBR entries (IdeMbr.h); a logical partition is typed in.
struct CardWin { uint32_t lba, len; };

// Typed window. False = cancelled or unchanged.
static bool rawEditWin(CardWin& w) {
    char cur[32];
    if (w.len) snprintf(cur, sizeof cur, "%u/%u", (unsigned)w.lba, (unsigned)w.len);
    else       snprintf(cur, sizeof cur, "0/0");
    string in = cur;
    if (!uiPrompt("Start / length, sectors", in, 22, false, true)) return false;
    if (in.empty()) { uiToast("0/0 = the whole card", true, 2500); return false; }
    unsigned v[2] = {0, 0};
    if (scanUints(in.c_str(), '/', v, 2) != 2) {
        uiToast("Format: start/len", true, 2000);
        return false;
    }
    w.lba = v[0];
    w.len = v[1];        // 0 = from `start` to the end of the card
    return true;
}

// What a window is, for the row and the list's cursor: 0 = the whole card, 1..4 = that
// MBR entry, -1 = typed numbers. p may be nullptr when n <= 0.
static int rawPartOf(const CardWin& w, const IDE::MbrPart* p, int n) {
    if (!w.lba && !w.len) return 0;
    if (n > 0)
        for (int i = 0; i < IDE::MBR_PARTS; i++)
            if (p[i].type && p[i].lba == w.lba && p[i].sectors == w.len) return i + 1;
    return -1;
}
static int ideRawPartOf(uint8_t slot, const IDE::MbrPart* p, int n) {
    return rawPartOf(CardWin{ Config::ide_raw_lba[slot], Config::ide_raw_len[slot] }, p, n);
}

// The window in words, for a row: one sector read (the MBR) per call.
static string rawWinText(const CardWin& w) {
    IDE::MbrPart p[IDE::MBR_PARTS];
    const int n = IDE::mbrParts(p);
    if (n < 0) return "no card";
    const int part = rawPartOf(w, p, n);
    char b[40];
    if (part == 0)     snprintf(b, sizeof b, "whole card");
    else if (part > 0) snprintf(b, sizeof b, "part %d  %u MB", part, (unsigned)(w.len / 2048u));
    else               snprintf(b, sizeof b, "window %u+%u", (unsigned)w.lba, (unsigned)w.len);
    return b;
}

static const char* idePartType(uint8_t t) {
    switch (t) {
        case 0x0B: case 0x0C: return "FAT32";
        case 0x04: case 0x06: case 0x0E: return "FAT16";
        case 0x01: return "FAT12";
        case 0x07: return "exFAT";
        case 0x83: return "Linux";
        default:   return nullptr;
    }
}

// The source list: an image file (when the interface takes one), the whole card, the
// card's partitions, a typed window. PICK_WINDOW fills `w`.
enum { PICK_CANCEL = 0, PICK_IMAGE = 1, PICK_WINDOW = 2 };
static int rawSourcePick(bool imageOpt, bool curIsImage, CardWin& w) {
    enum { SRC_IMAGE = -1, SRC_WHOLE = -2, SRC_WINDOW = -3 };
    IDE::MbrPart p[IDE::MBR_PARTS];
    const int n = IDE::mbrParts(p);
    if (n < 0) return imageOpt ? PICK_IMAGE : PICK_CANCEL;   // no card: an image is the only source
    // "SD card: part 8  FAT16 1023 MB": for this call only (was 256 B of .bss).
    typedef char Row[32];
    ScopedHeap rowsMem(IDE::MBR_PARTS * sizeof(Row));
    if (!rowsMem) return PICK_CANCEL;
    Row* rows = rowsMem.as<Row>();
    const char* items[IDE::MBR_PARTS + 3];
    int tags[IDE::MBR_PARTS + 3], m = 0, np = 0, initial = 0;
    const int cur = curIsImage ? -2 : rawPartOf(w, p, n);
    if (imageOpt) { items[m] = TXT_IDE_SRC_IMAGE; tags[m++] = SRC_IMAGE; }
    if (cur == 0) initial = m;
    items[m] = TXT_IDE_SRC_WHOLE; tags[m++] = SRC_WHOLE;
    // A super-floppy card has FAT at LBA 0 and no table: there is nothing to list.
    // Entries 5-8 are the logical volumes of the extended container (IdeMbr.h).
    if (n > 0)
        for (int i = 0; i < IDE::MBR_PARTS; i++) {
            if (!p[i].type || !p[i].sectors) continue;      // empty slot of the table
            const uint32_t mb = p[i].sectors / 2048u;
            const char* ty = idePartType(p[i].type);
            char t[8];
            if (!ty) { snprintf(t, sizeof t, "%02X", (unsigned)p[i].type); ty = t; }
            if (mb >= 1024)
                snprintf(rows[np], sizeof rows[0], "SD card: part %d  %s %u.%u GB", i + 1, ty,
                         (unsigned)(mb / 1024), (unsigned)((mb % 1024) * 10 / 1024));
            else
                snprintf(rows[np], sizeof rows[0], "SD card: part %d  %s %u MB", i + 1, ty,
                         (unsigned)mb);
            if (cur == i + 1) initial = m;
            items[m] = rows[np++]; tags[m++] = i;
        }
    if (cur == -1) initial = m;
    items[m] = TXT_IDE_SRC_WINDOW; tags[m++] = SRC_WINDOW;

    const int pick = uiPickList(TXT_IDE_SRC_TITLE, items, m, initial);
    if (pick < 0 || pick >= m) return PICK_CANCEL;
    switch (tags[pick]) {
        case SRC_IMAGE:  return PICK_IMAGE;
        case SRC_WHOLE:  w.lba = 0; w.len = 0; return PICK_WINDOW;
        case SRC_WINDOW: return rawEditWin(w) ? PICK_WINDOW : PICK_CANCEL;
        default:         w.lba = p[tags[pick]].lba; w.len = p[tags[pick]].sectors; return PICK_WINDOW;
    }
}

// Typed window: from the source list, or F2 on a raw slot (which keeps its mode).
static void ideApplyWin(uint8_t slot, const CardWin& w) {
    if (!Config::ide_raw[slot]) Config::ide_raw[slot] = 1;
    Config::ide_raw_lba[slot] = w.lba;
    Config::ide_raw_len[slot] = w.len;
    IDE::init();
    Config::save();
    ideRawToast("SD card window", slot, !IDE::isRaw(slot));
}
static void ideEditRawWin(uint8_t slot) {
    CardWin w{ Config::ide_raw_lba[slot], Config::ide_raw_len[slot] };
    if (rawEditWin(w)) ideApplyWin(slot, w);
}

// Enter on an IDE slot. True = the user wants an image file (the caller browses).
static bool ideSourcePick(uint8_t slot) {
    CardWin w{ Config::ide_raw_lba[slot], Config::ide_raw_len[slot] };
    const int r = rawSourcePick(true, !Config::ide_raw[slot], w);
    if (r == PICK_IMAGE) return true;
    if (r == PICK_WINDOW) {
        // picking the card lands on read-only (see above); a slot already on the card keeps its mode
        if (Config::ide_raw[slot]) ideApplyWin(slot, w); else ideSetRaw(slot, w.lba, w.len);
    }
    return false;
}

// ── esxDOS's card and the Z-Controller's ─────────────────────────────────────
// DivSD: the one row says which part of the card esxDOS sees (Config::esx_raw_lba/len),
// Enter picks it, F2 types it, F8 = the whole card again. DivIDE hd0: an image or the
// card (Config::esx_raw), the IDE slot's shape — read-only first, F6 for writes.
// The Z-Controller: the card (window) or an image (Config::zc_image).
static bool esxIsDivSd()  { return Stage::get(SET_ESXDOS) == 3; }
static bool esxIsDivIde() { return Stage::get(SET_ESXDOS) == 2; }

// Both guests on one physical card: the windows may share sectors (the default,
// 0/0 for both, is the whole card twice). Reads are fine; two guest file systems
// writing one volume corrupt it, so a pick that overlaps asks first and the rows say so.
static bool winOverlap(const CardWin& a, const CardWin& b) {
    const uint32_t ae = a.len ? a.lba + a.len : 0xFFFFFFFFu;
    const uint32_t be = b.len ? b.lba + b.len : 0xFFFFFFFFu;
    return a.lba < be && b.lba < ae;
}
// The window the other interface has on the card; false = it is off or on an image.
static bool esxCardWin(CardWin& w) {
    if (!(esxIsDivSd() || (esxIsDivIde() && Config::esx_raw))) return false;
    w = CardWin{ Config::esx_raw_lba, Config::esx_raw_len };
    return true;
}
static bool zcCardWin(CardWin& w) {
    if (!Stage::get(SET_ZCONTROLLER) || !Config::zc_image.empty()) return false;
    w = CardWin{ Config::zc_raw_lba, Config::zc_raw_len };
    return true;
}
static bool esxZcShared() {
    CardWin e, z;
    return esxCardWin(e) && zcCardWin(z) && winOverlap(e, z);
}
// False = the user backed out of a shared window.
static bool sharedOk(const CardWin& mine, bool forZc) {
    CardWin other;
    if (!(forZc ? esxCardWin(other) : zcCardWin(other)) || !winOverlap(mine, other)) return true;
    return uiConfirm(TXT_CARD_SHARED, TXT_CARD_SHARED_T);   // Default No
}

static void esxApplyWin(const CardWin& w, bool divide) {
    if (!sharedOk(w, false)) return;
    Config::esx_raw_lba = w.lba;
    Config::esx_raw_len = w.len;
    if (divide && !Config::esx_raw) Config::esx_raw = 1;   // the card, read-only first
    DivMMC::init();
    Config::save();
    char b[64];
    snprintf(b, sizeof b, "esxDOS SD card: %s", rawWinText(w).c_str());
    uiToast(b, false, 2500);
}

// Enter on esxDOS's rows. True = the user wants an image file (the caller browses).
static bool esxSourcePick(uint8_t slot) {
    if (esxIsDivSd()) {
        CardWin w{ Config::esx_raw_lba, Config::esx_raw_len };
        if (rawSourcePick(false, false, w) == PICK_WINDOW) esxApplyWin(w, false);
        return false;
    }
    if (esxIsDivIde() && slot == 0) {
        CardWin w{ Config::esx_raw_lba, Config::esx_raw_len };
        const int r = rawSourcePick(true, !Config::esx_raw, w);
        if (r == PICK_IMAGE) return true;
        if (r == PICK_WINDOW) esxApplyWin(w, true);
        return false;
    }
    return true;
}

static void esxToggleWrite() {
    if (!esxIsDivIde() || !Config::esx_raw) return;
    const uint8_t v = Config::esx_raw == 1 ? 2 : 1;
    if (v == 2 && !uiConfirm(TXT_IDE_RAW_WARN, TXT_IDE_RAW_WARN_T)) return;   // Default No: Enter must not destroy
    Config::esx_raw = v;
    DivMMC::init();
    Config::save();
    uiToast(v == 2 ? "SD card: writes go to the card!" : "SD card read-only", v == 2, 3000);
}

static void zcApplyWin(const CardWin& w) {
    if (!sharedOk(w, true)) return;
    Config::zc_image.clear();
    Config::zc_raw_lba = w.lba;
    Config::zc_raw_len = w.len;
    DivMMC::zcMedium();
    Config::save();
    char b[64];
    snprintf(b, sizeof b, "Z-Controller: %s", rawWinText(w).c_str());
    uiToast(b, false, 2500);
}

// Enter on the Z-Controller's row. True = the user wants an image file.
static bool zcSourcePick() {
    CardWin w{ Config::zc_raw_lba, Config::zc_raw_len };
    const int r = rawSourcePick(true, !Config::zc_image.empty(), w);
    if (r == PICK_IMAGE) return true;
    if (r == PICK_WINDOW) zcApplyWin(w);
    return false;
}

// The verbs on esxDOS's and the Z-Controller's rows depend on the mode and on what the
// row holds (owner, 2026-11-03: the level's generic "F2 Write protect" over a row whose
// F2 types the SD window), so the right pane is built per row, not from a static list.
static uint8_t verbLine(const char* const* v, int line, char* label) {
    int n = 0;
    while (v[n]) n++;
    if (line < 0 || line >= n) return DYN_INFO_END;
    snprintf(label, NM_DYN_LABEL_LEN, "%s", v[line]);
    return DYN_INFO_HINT;
}
// F2 is write protect everywhere (the Beta-drive verb, owner 2026-11-03), F9 the window.
static uint8_t esxInfo(int32_t tag, int line, char* label, char*) {
    static const char* const divsd[]   = { SYM_ENTER " Pick the SD window", "F2  Write protect",
                                           "F8  The whole card", "F9  Type start / length", nullptr };
    static const char* const hd0card[] = { SYM_ENTER " Image or SD card", "F2  Write protect",
                                           "F8  Eject", "F9  SD window", nullptr };
    static const char* const hd0[]     = { SYM_ENTER " Image or SD card", "F2  Write protect",
                                           "F8  Eject", nullptr };
    static const char* const image[]   = { SYM_ENTER " Mount a file", "F2  Write protect",
                                           "F8  Eject", nullptr };
    if (esxIsDivSd()) return verbLine(divsd, line, label);
    if (esxIsDivIde() && tag == 0) return verbLine(Config::esx_raw ? hd0card : hd0, line, label);
    return verbLine(image, line, label);
}
static uint8_t zcInfo(int32_t, int line, char* label, char*) {
    static const char* const card[]  = { SYM_ENTER " Image or SD card", "F2  Write protect",
                                         "F8  The whole card", "F9  SD window", nullptr };
    static const char* const image[] = { SYM_ENTER " Image or SD card", "F2  Write protect",
                                         "F8  Eject", nullptr };
    return verbLine(Config::zc_image.empty() ? card : image, line, label);
}

// The WP badge of an IDE / esxDOS / ZC row (F2 toggles it in keySlots): a card
// window shows its read-only mode, an image its Config::*_wp bit.
static bool ideWpShown(uint8_t i) { return Config::ide_raw[i] ? Config::ide_raw[i] == 1 : ((Config::ide_wp >> i) & 1) != 0; }
static bool esxWpShown(uint8_t i) {
    if (esxIsDivIde() && i == 0 && Config::esx_raw) return Config::esx_raw == 1;
    return ((Config::esx_wp >> i) & 1) != 0;
}

static void buildSlots(DynRows& d, DiskIface iface) {
    if (iface == IFACE_ESX) d.info = esxInfo;
    if (iface == IFACE_ZC)  d.info = zcInfo;
    const uint8_t n = (iface == IFACE_ESX) ? esxStagedSlots()
                    : (iface == IFACE_IDE) ? ideStagedSlots()
                    : (iface == IFACE_ZC)  ? (Stage::get(SET_ZCONTROLLER) ? 1 : 0)
                                           : DiskSlots::slotCount(iface);
    if (!n) {
        // esxDOS exposes no slots while the interface is off; say so rather than
        // showing an empty pane.
        d.add("No slots", "interface off", 0, true);
        return;
    }
    const bool wpCol = DiskSlots::slotHasWP(iface);
    for (uint8_t i = 0; i < n; i++) {
        if (iface == IFACE_ZC) {
            // The one card: an image's name, or which part of the SD card it is.
            const string& p = Config::zc_image;
            if (!p.empty()) {
                const size_t sl = p.rfind('/');
                d.add("Card  image", (sl == string::npos ? p : p.substr(sl + 1)).c_str(), 0, false);
            } else {
                string t = rawWinText(CardWin{ Config::zc_raw_lba, Config::zc_raw_len });
                if (esxZcShared()) t += "  shared";           // the same sectors as esxDOS's
                d.add("Card  SD", t.c_str(), 0, false);
            }
            d.badgeLast("WP", Config::zc_wp);
            continue;
        }
        if (iface == IFACE_ESX && esxIsDivSd()) {
            string t = rawWinText(CardWin{ Config::esx_raw_lba, Config::esx_raw_len });
            if (esxZcShared()) t += "  shared";               // the same sectors as the ZC's
            d.add("SD card", t.c_str(), 0, false);
            d.badgeLast("WP", esxWpShown(0));
            continue;
        }
        if (iface == IFACE_ESX && esxIsDivIde() && i == 0 && Config::esx_raw) {
            string t = rawWinText(CardWin{ Config::esx_raw_lba, Config::esx_raw_len });
            if (esxZcShared()) t += "  shared";
            d.add("hd0  SD card", t.c_str(), 0, false);
            d.badgeLast("WP", esxWpShown(0));
            continue;
        }
        if (iface == IFACE_IDE) {
            // The image name is long and the geometry is what you came for, so the
            // row reads "hd0 master  <name>" with C/H/S in the value column.
            string nm_ = DiskSlots::slotLabel(iface, i);
            if (Config::ide_raw[i]) {
                // No file to name: the medium IS the card's window, and whether the
                // guest may write to it is the one thing to see at a glance.
                // One sector read, and only for a raw slot: this level builds on entry.
                IDE::MbrPart pt[IDE::MBR_PARTS];
                const int pn = IDE::mbrParts(pt);
                const int part = ideRawPartOf(i, pt, pn);
                if (part > 0) { nm_ += "  SD part "; nm_ += (char)('0' + part); }
                else          nm_ += part == 0 ? "  SD card" : "  SD window";
                d.add(nm_.c_str(), ideGeoText(i).c_str(), i, false);
                d.badgeLast("WP", ideWpShown(i));
                continue;
            }
            const string& p = Config::ide_image[i];
            if (!p.empty()) {
                const size_t sl = p.rfind('/');
                nm_ += "  " + (sl == string::npos ? p : p.substr(sl + 1));
            }
            d.add(nm_.c_str(), ideGeoText(i).c_str(), i, false);
            d.badgeLast("WP", ideWpShown(i));
            continue;
        }
        string fn = DiskSlots::slotFname(iface, i);
        if (!fn.empty()) {
            const size_t sl = fn.rfind('/');
            if (sl != string::npos) fn = fn.substr(sl + 1);
        } else {
            fn = "<empty>";
        }
        d.add(DiskSlots::slotLabel(iface, i).c_str(), fn.c_str(), i, false);
        // WP used to be a " WP" suffix on the filename — i.e. the first thing lost when
        // the name was truncated, which is the normal case. As a badge next to "Drive A"
        // it is always visible, and F2 now has visible feedback on empty slots too.
        if (wpCol) d.badgeLast("WP", DiskSlots::slotWP(iface, i));
        else if (iface == IFACE_ESX) d.badgeLast("WP", esxWpShown(i));   // hd0 / hd1 images
    }
}

// Enter mounts (browsing for a file unless one was pre-armed), F2 flips write-protect,
// F8 ejects — the same three verbs the classic popup had, with the same persistence.
static void keySlots(DiskIface iface, int32_t slot, uint8_t key) {
    const uint8_t idx = (uint8_t)slot;
    Debug::log("slots: iface=%d slot=%u key=%u sp=%08x\n", (int)iface, (unsigned)idx, (unsigned)key, debug_sp());
    switch (key) {
        case 2:
            // Write protect on every interface, the Beta-drive verb (owner, 2026-11-03).
            // A card window's write side stays the raw-write confirmation (ideToggleWrite /
            // esxToggleWrite: enabling writes to the card is the one destructive step);
            // an image flips its Config::*_wp bit and the device re-reads it.
            if (iface == IFACE_IDE) {
                if (Config::ide_raw[idx]) { ideToggleWrite(idx); return; }   // saves by itself
                Config::ide_wp ^= (uint8_t)(1u << idx);
                IDE::init();
                break;
            }
            if (iface == IFACE_ESX) {
                if (esxIsDivIde() && idx == 0 && Config::esx_raw) { esxToggleWrite(); return; }
                Config::esx_wp ^= (uint8_t)(1u << idx);
                DivMMC::init();
                break;
            }
            if (iface == IFACE_ZC) {
                Config::zc_wp = !Config::zc_wp;
                DivMMC::zcMedium();
                break;
            }
            if (!DiskSlots::slotHasWP(iface)) return;
            DiskSlots::slotToggleWP(iface, idx);
            break;
        case 9:
            // The medium's shape: a raw slot's card window, an IDE image's C/H/S.
            if (iface == IFACE_IDE) {
                if (Config::ide_raw[idx]) ideEditRawWin(idx); else ideEditChs(idx);
                break;
            }
            if (iface == IFACE_ESX && (esxIsDivSd() || (esxIsDivIde() && idx == 0 && Config::esx_raw))) {
                CardWin w{ Config::esx_raw_lba, Config::esx_raw_len };
                if (rawEditWin(w)) esxApplyWin(w, esxIsDivIde());
                break;
            }
            if (iface == IFACE_ZC) {
                if (!Config::zc_image.empty()) return;      // an image has no window
                CardWin w{ Config::zc_raw_lba, Config::zc_raw_len };
                if (rawEditWin(w)) zcApplyWin(w);
                break;
            }
            return;
        case 8: {
            if (iface == IFACE_ESX && esxIsDivSd()) {              // the whole card again
                if (!Config::esx_raw_lba && !Config::esx_raw_len) return;
                esxApplyWin(CardWin{ 0, 0 }, false);
                return;
            }
            if (iface == IFACE_ZC && Config::zc_image.empty()) {   // (an image: slotEject below)
                if (!Config::zc_raw_lba && !Config::zc_raw_len) return;
                zcApplyWin(CardWin{ 0, 0 });
                return;
            }
            // A raw slot has no file name, so the usual "empty slot" test would
            // swallow the eject that turns it off.
            if (DiskSlots::slotFname(iface, idx).empty() &&
                !(iface == IFACE_IDE && Config::ide_raw[idx]) &&
                !(iface == IFACE_ESX && idx == 0 && Config::esx_raw)) return;
            DiskSlots::slotEject(iface, idx);
            break;
        }
        default:
            return;             // F3/F4 are persist-level verbs, not ours
        case 0: {
            // The armed file stays armed for the whole session (cleared by runDiskSlots
            // on exit), so Enter on another slot mounts the same image there — matching
            // the classic popup, where every Enter mounts `fname` into the focused slot.
            string fname = s_armedFile;
            if (fname.empty()) {
                if (iface == IFACE_IDE && !ideSourcePick(idx)) return;  // saves by itself
                if (iface == IFACE_ESX && !esxSourcePick(idx)) return;
                if (iface == IFACE_ZC && !zcSourcePick()) return;
                const bool img = (iface == IFACE_ESX || iface == IFACE_IDE || iface == IFACE_ZC);
                const uint8_t ftype = img ? DISK_IMGFILE : DISK_DSKFILE;
                string& dir = img ? FileUtils::IMG_Path : FileUtils::DSK_Path;
                const string pick = nm::browseFile(dir, TXT_SLOT_PICK, ftype);
                if (pick.empty()) return;
                fname = dir + pick.substr(1);
                if (FileUtils::getLCaseExt(fname) == "zip") {
                    const string zf = ZipExtract::extract(fname, ftype);
                    if (zf.empty()) { uiToast(TXT_MSG_ZIP_ERR, true, 1500); return; }
                    if (zf == "\x1b") return;
                    fname = zf;
                }
            }
            Debug::log("slots: mounting '%s' sp=%08x\n", fname.c_str(), debug_sp());
            DiskSlots::slotMount(iface, idx, fname);
            break;
        }
    }
    Config::save();     // the classic popup persists on every verb too
}

void slots_buildBeta(DynRows& d) { buildSlots(d, IFACE_BETA); }
void slots_buildMb02(DynRows& d) { buildSlots(d, IFACE_MB02); }
void slots_buildP3  (DynRows& d) { buildSlots(d, IFACE_PLUS3); }
void slots_buildSam (DynRows& d) { buildSlots(d, IFACE_SAM); }
void slots_buildEp  (DynRows& d) { buildSlots(d, IFACE_EP); }
void slots_buildLynx(DynRows& d) { buildSlots(d, IFACE_LYNX); }
void slots_buildMdv (DynRows& d) { buildSlots(d, IFACE_MDV); }
void slots_keyMdv (int32_t s, uint8_t k) { keySlots(IFACE_MDV, s, k); }
void slots_buildEsx (DynRows& d) { buildSlots(d, IFACE_ESX);  }
void slots_buildIde (DynRows& d) { buildSlots(d, IFACE_IDE);  }
void slots_buildZc  (DynRows& d) { buildSlots(d, IFACE_ZC);   }
void slots_keyZc  (int32_t s, uint8_t k) { keySlots(IFACE_ZC,   s, k); }
void slots_keyBeta(int32_t s, uint8_t k) { keySlots(IFACE_BETA, s, k); }
void slots_keyMb02(int32_t s, uint8_t k) { keySlots(IFACE_MB02, s, k); }
void slots_keyP3  (int32_t s, uint8_t k) { keySlots(IFACE_PLUS3, s, k); }
void slots_keySam (int32_t s, uint8_t k) { keySlots(IFACE_SAM, s, k); }
void slots_keyEp  (int32_t s, uint8_t k) { keySlots(IFACE_EP, s, k); }
void slots_keyLynx(int32_t s, uint8_t k) { keySlots(IFACE_LYNX, s, k); }
void slots_keyEsx (int32_t s, uint8_t k) { keySlots(IFACE_ESX,  s, k); }
void slots_keyIde (int32_t s, uint8_t k) { keySlots(IFACE_IDE,  s, k); }

// ── Reset ──────────────────────────────────────────────────────────────────────
// Bodies lifted from the classic handlers so behaviour is identical. confirmReboot() is
// file-static over there, so it is re-stated here (one line).

static bool confirm(const char* dlg) {
    return uiConfirm(dlg);
}

bool p_mosPresent() {
    FILINFO fi;
    return f_stat(MOS_FILE, &fi) == FR_OK;
}

void act_resetSoft() {
    if (Config::last_ram_file != NO_RAM_FILE) {
        if (!LoadSnapshot(Config::last_ram_file, A_NONE, R_NONE))
            uiToast(TXT_MSG_SNAP_ERR, true, 1500);
        else
            Config::ram_file = Config::last_ram_file;
    } else {
        ESPectrum::reset();
    }
    requestClose();               // the machine restarted: get out of the way
}

void act_resetHard() {
    if (Config::ram_file != NO_RAM_FILE) Config::ram_file = NO_RAM_FILE;
    Config::last_ram_file = NO_RAM_FILE;
    if (Z80Ops::isEnt) Ep::coldStart();   // the EP's plain reset is a warm EXOS start
    ESPectrum::reset();
    requestClose();
}

// Debug > Crash test: a real fault on core0 (an undefined instruction), to check the
// fault path end to end: the SIGBUS dump on the UART, the reboot and the
// "Restarted after a crash" notice on the next boot (main.cpp, crash_reboot).
void act_debugCrash() {
    if (!confirm(TXT_DLG_CRASH)) return;
    Debug::log("Debug > Crash test: udf on core0");
#if HOST_BUILD
    abort();
#else
    __asm volatile ("udf #0");
#endif
}

// Debug > Panic test: the SDK panic() path (crash_panic in main.cpp), the one
// pico_malloc's "Out of memory" takes.
void act_debugPanic() {
    if (!confirm(TXT_DLG_CRASH)) return;
    Debug::log("Debug > Panic test");
#if HOST_BUILD
    abort();
#else
    panic("Panic test from the Debug menu");
#endif
}

void act_resetBoard() {
    if (!confirm(TXT_DLG_REBOOT)) return;
    Config::ram_file = NO_RAM_FILE;
    Config::save();
    OSD::esp_hard_reset();        // never returns
}

#if BOARD_UNIVERSAL
// The universal image's carrier (BoardSelect.cpp): the choice is written to the board
// block on the next boot, where a flash write is safe; BOARD_ID_NONE = autodetect.
// The settings that follow are the new board's own (its config dir).
void act_board(int32_t id) {
    if ((unsigned)id == g_board.id && board_source() == BOARD_SRC_MENU) { requestClose(); return; }
    if (!confirm(TXT_DLG_REBOOT)) return;
    if (!board_choose((unsigned)id)) return;
    Config::ram_file = NO_RAM_FILE;
    Config::save();
    OSD::esp_hard_reset();        // never returns
}
#if defined(BOARD_UNIVERSAL_W) && BOARD_UNIVERSAL_W
// UVp2w: the W module, when the radio probe got it wrong (or to probe again: 0xFF).
void act_boardModule(int32_t m) {
    if (!confirm(TXT_DLG_REBOOT)) return;
    if (!board_choose_module((unsigned)m & 0xFF)) return;
    Config::ram_file = NO_RAM_FILE;
    Config::save();
    OSD::esp_hard_reset();        // never returns
}
#endif
#endif

void act_resetMOS() {
    if (!confirm(TXT_DLG_MOS)) return;
    f_unlink(MOS_FILE);
    OSD::esp_hard_reset();
}

void act_resetFactory() {
    if (!confirm(TXT_DLG_FACTORY)) return;
    // Wiping storage.nvs IS the factory state now: load() has no fallback to fall
    // into, so no marker file is needed to suppress one. Saved profiles are left
    // alone — this resets the settings, it does not throw away the user's work.
    Stage::discard();             // this replaces the whole config: staged edits are moot
    f_unlink(STORAGE_NVS);
    OSD::esp_hard_reset();
}

// ── config profiles ────────────────────────────────────────────────────────────
// Options > My settings: one K_PICK row whose right pane IS the slot list, with
// the verbs on the function keys (Enter/F3 load, F4 save, F6 rename, F8 remove).
// Slot numbering and the name-inside-the-file are the fast-snapshot slots' model;
// the single list is not, and it exists because Save and Load as two levels of
// the same 40 slots said one thing twice. Config owns the files
// (Config::profile*); this is only the dialogue around them.

// The list itself: a runtime Option table (K_PICK reads it through dopts), value =
// slot number. It has to be CACHED — the renderer asks for it once per drawn row
// and the nav on every cursor move, while each row costs an SD read; that is the
// same reason a dynamic LEVEL is built only when it is entered. And it has to be
// ALLOCATED — 40 rows of label plus table is ~1.2 KB, which is not worth carrying
// in .bss on every board for a list opened once in a while. One block for the
// menu session, freed on the way out (profilesSessionEnd).
#define PROF_LBL_LEN 20                 // the right pane shows ~15 glyphs
struct ProfRows {
    Option opts[CONFIG_PROFILE_SLOTS];
    char   lbl[CONFIG_PROFILE_SLOTS][PROF_LBL_LEN];
};
static ProfRows* s_prof = nullptr;
static bool      s_prof_valid = false;

extern "C" size_t getLargestAllocatable(void);

static void profilesInvalidate() { s_prof_valid = false; }

void profilesSessionBegin() { s_prof_valid = false; }

void profilesSessionEnd() {
    free(s_prof);
    s_prof = nullptr;
    s_prof_valid = false;
}

const Option* profiles_rows(uint8_t& cnt) {
    if (!s_prof) {
        // No room: an empty list is honest — the row greys out rather than lying
        // about what is on the card.
        if (getLargestAllocatable() > sizeof(ProfRows) + 2048)
            s_prof = (ProfRows*)malloc(sizeof(ProfRows));
        if (!s_prof) { cnt = 0; return nullptr; }
        s_prof_valid = false;
    }
    cnt = CONFIG_PROFILE_SLOTS;
    if (s_prof_valid) return s_prof->opts;
    for (uint8_t i = 1; i <= CONFIG_PROFILE_SLOTS; i++) {
        const string name = Config::profileName(i);
        char* lbl = s_prof->lbl[i - 1];
        if (name.empty())
            snprintf(lbl, PROF_LBL_LEN, "#%02u", i);
        else
            snprintf(lbl, PROF_LBL_LEN, "#%02u %s", i,
                     name == "\x01" ? TXT_SLOT_NONAME : name.c_str());
        s_prof->opts[i - 1] = { lbl, (int32_t)i, nullptr };
    }
    s_prof_valid = true;
    return s_prof->opts;
}

// The row carries the active profile, so it is visible without stepping into the
// list. The NAME only: the list is right there and spells out the slot number.
static char s_prof_vlabel[NM_DYN_VALUE_LEN];
static int  s_prof_vlabel_slot = -1;      // -1 = not resolved yet

const char* profiles_vlabel() {
    const uint8_t slot = Config::profile_slot;
    if (!slot) return nullptr;
    if (!s_prof_valid) s_prof_vlabel_slot = -1;   // a rename may have changed it
    if (s_prof_vlabel_slot != (int)slot) {
        const string name = Config::profileName(slot);
        if (name.empty()) return nullptr;             // points at a deleted slot
        snprintf(s_prof_vlabel, sizeof(s_prof_vlabel), "%s",
                 name == "\x01" ? TXT_SLOT_NONAME : name.c_str());
        capRowValue(s_prof_vlabel);
        s_prof_vlabel_slot = slot;
    }
    return s_prof_vlabel;
}

// One handler for every verb the list offers. `key` is 0 for Enter and the
// function-key number otherwise, exactly as a dynamic level's rowkey.
void profiles_key(int32_t tag, uint8_t key) {
    const uint8_t slot = (uint8_t)tag;
    const string name = Config::profileName(slot);
    const bool empty = name.empty();

    if (key == 6) {                                   // F6 rename
        if (empty) return;
        string nn = (name == "\x01") ? "" : name;
        if (uiPrompt(TXT_PROF_NAME, nn, 40)) {
            Config::profileRename(slot, nn);
            profilesInvalidate();
        }
        return;
    }
    if (key == 8) {                                   // F8 remove
        if (empty) return;
        char q[64];
        snprintf(q, sizeof(q), "Remove profile #%02u ?", slot);
        if (uiConfirm(q)) {
            Config::profileDelete(slot);
            profilesInvalidate();
        }
        return;
    }
    if (key == 4) {                                   // F4 save here
        // A profile records the APPLIED config, which is what Config holds; staged
        // edits have not been committed and would silently not be in it.
        if (Stage::anyDirty() && !uiConfirm(TXT_DLG_PROF_DIRTY)) return;
        string nm_ = empty ? string() : name;
        if (!empty) {                                 // occupied: confirm the overwrite
            if (!uiConfirm(TXT_DLG_SLOT_OVER, nullptr, /*default_yes=*/true)) return;
            if (nm_ == "\x01") nm_.clear();
        } else if (!uiPrompt(TXT_PROF_NAME, nm_, 40)) {
            return;
        }
        uiBusy(TXT_MSG_SAVING);
        const bool ok = Config::profileSave(slot, nm_);
        profilesInvalidate();
        uiToast(ok ? TXT_MSG_CFG_SAVED : TXT_MSG_CFG_SAVE_ERR, !ok, ok ? 700 : 2000);
        return;
    }
    if (key != 0 && key != 3) return;                 // Enter and F3 both load
    if (empty) { uiToast(TXT_MSG_SLOT_EMPTY, true, 1200); return; }
    if (!uiConfirm(TXT_DLG_PROF_LOAD)) return;
    // The profile replaces the whole config, so staged edits are moot — and the
    // reboot is not optional: most of what a profile carries is reboot-class.
    Stage::discard();
    if (!Config::profileLoad(slot)) { uiToast(TXT_MSG_PROF_LOAD_ERR, true, 2000); return; }
    OSD::esp_settings_reboot();                       // never returns (warm unless video / clock differ)
}

// ── Network ────────────────────────────────────────────────────────────────────
// The classic Network branch as new-UI flows. Status is cached because
// ZiFiAT::getStatus is a blocking AT round-trip: one query per invalidation, and
// only when WiFi is in use — opening the menu with WiFi off never powers the ESP.

static bool s_netStValid = false;
static bool s_netConn = false;
static char s_wifiLabel[NM_DYN_VALUE_LEN];

// Tracks the link state the cached label was built from; -1 = unknown, which
// makes the next netStatusTick() re-seed instead of reporting a change (the
// label is about to be rebuilt by vl_wifi() anyway).
static int s_netStSig = -1;

void netStatusInvalidate() { s_netStValid = false; s_netStSig = -1; }

// See UiActions.h. Built only from flags the two state machines already keep —
// no radio traffic — so it is safe to call from the 200 Hz idle loop; the
// blocking AT query on the ESP path still happens once per change, lazily,
// inside the vl_wifi() that follows.
bool netStatusTick() {
    const int sig = (ZiFiAT::connected ? 1 : 0) | (ZiFiAT::autoSyncBusy() ? 2 : 0);
    if (s_netStSig == sig) return false;
    const bool changed = (s_netStSig >= 0);   // first sample after an invalidate: seed only
    s_netStSig = sig;
    if (changed) s_netStValid = false;
    return changed;
}

static void netStatusRefresh() {
    if (s_netStValid) return;
    s_netStValid = true;
    string ssid, ip;
    s_netConn = (Config::wifi_enabled || ZiFiAT::connected) && ZiFiAT::getStatus(ssid, ip);
    if (s_netConn)
        // The IP is what you came for once the link is up (the SSID is in the
        // disconnect dialog); capped so it never outgrows the value column.
        snprintf(s_wifiLabel, sizeof(s_wifiLabel), "On %.18s", ip.c_str());
    else if (ZiFiAT::autoSyncBusy())
        snprintf(s_wifiLabel, sizeof(s_wifiLabel), "connecting...");
    else if (Config::wifi_enabled)
        snprintf(s_wifiLabel, sizeof(s_wifiLabel), "On (offline)");
    else
        snprintf(s_wifiLabel, sizeof(s_wifiLabel), "Off");
}

const char* vl_wifi() {
    netStatusRefresh();
    return s_wifiLabel;
}

// Runtime option table for the Transport radio (NM_RADIO_D): the pair list is
// per-board, so no static array can spell it out. Values match get_/put_
// zifiTransport in UiStage.cpp: 0 = Off, 1 = USB, 10+i = GPIO pair i. Long rows
// ("GPIO 20/21  off: WAV+MIDI") carry a short slabel ("20/21") for the left
// column. Built once — the board's pins never change at runtime — in a Buffer::pcold
// block (butter PSRAM, else heap), not 756 B of SRAM .bss (2026-11-21). No memory:
// "Off" alone, from a const row.
const Option* zifi_transportOpts(uint8_t& cnt) {
    struct Tab {
        Option opts[3 + BoardPins::ZIFI_MAX_PAIRS];
        char lbl[BoardPins::ZIFI_MAX_PAIRS][40];
        char slbl[BoardPins::ZIFI_MAX_PAIRS][8];
    };
    static Tab* t = nullptr;
    static uint8_t n = 0;
    if (!t) {
        t = (Tab*)Buffer::pcold(sizeof(Tab));
        if (!t) {
            static const Option kOff[] = { { "Off", 0, nullptr } };
            cnt = 1;
            return kOff;
        }
    }
    Option* opts = t->opts;
    auto& lbl = t->lbl;
    auto& slbl = t->slbl;
    if (!n) {
        opts[n++] = { "Off", 0, nullptr };
#if PICOSPECCY_WIFI
        opts[n++] = { MENU_WIFI_ONCHIP_LABEL, 2, "CYW43" };
#elif PICOSPECCY_AIRLIFT
        if (BOARD_IS(FRUIT_JAM))
            opts[n++] = { MENU_WIFI_AIRLIFT_LABEL, 2, "ESP32" };
#endif
#if defined(KBDUSB)
        opts[n++] = { MENU_ZIFI_USB_LABEL, 1, "USB" };
#endif
        const int np = BoardPins::zifiPairCount();
        for (int i = 0; i < np && i < (int)BoardPins::ZIFI_MAX_PAIRS; i++) {
            const BoardPins::UartPair* p = BoardPins::zifiPair(i);
            snprintf(lbl[i], sizeof(lbl[i]), "GPIO %u/%u%s%s", p->tx, p->rx,
                     p->note[0] ? "  " : "", p->note);
            snprintf(slbl[i], sizeof(slbl[i]), "%u/%u", p->tx, p->rx);
            opts[n++] = { lbl[i], 10 + i, slbl[i] };
        }
    }
    cnt = n;
    return opts;
}

// ── WiFi in the right pane ─────────────────────────────────────────────────────
// The enable half of act_wifi keeps a live, scrollable log of the ESP-01 AT
// dialog in the menu's right pane — the scan AND the connect — while the SSID
// list takes the LEFT pane (where the menu rows were; Esc hands it back) and only
// the password keeps a modal box (the log is repainted underneath when it
// closes). The action runs under runModal, which repaints the whole chrome on
// return, so nothing here has to be undone.

static inline int paneRowY(int i) { return LY.body_y + LY.row_h * (i + 1); }

// The pane's title row (drawPaneTitles' slot). `right` is drawn right-aligned,
// dimmed — the list's "3/12" position.
static void paneTitle(const char* title, const char* right = nullptr) {
    const int y = LY.body_y;
    fill(LY.rx, y, LY.rw, LY.row_h, C_PANEL);
    int avail = LY.rw - 2 * LY.pad;
    if (right && right[0]) {
        const int rw = textWidth(right);
        text(LY.rx + LY.rw - LY.pad - rw, y + 1, right, C_TEXT_DIM);
        avail -= rw + LY.pad;
    }
    textClip(LY.rx + LY.pad, y + 1, avail, title, C_WHITE);
    hline(LY.rx, y + LY.row_h - 1, LY.rw, C_SEP);
}

static void paneClearBody() {
    fill(LY.rx, LY.body_y + LY.row_h, LY.rw, LY.body_h - LY.row_h, C_PANEL);
}

static void paneRow(int i, const char* s, UiColor ink) {
    if (i < 0 || i >= LY.body_rows) return;
    const int y = paneRowY(i);
    fill(LY.rx, y, LY.rw, LY.row_h, C_PANEL);
    textClip(LY.rx + LY.pad, y + 1, LY.rw - 2 * LY.pad, s, ink);
}

// Footer hint for the flow's current step — drawFooter's geometry, our text.
static void paneFooter(const char* hint) {
    const int y = LY.iy + LY.ih - LY.foot_h;
    fill(LY.ix, y, LY.iw, LY.foot_h, C_FOOT_BG);
    hline(LY.ix, y, LY.iw, C_SEP);
    text(LY.ix + LY.pad, y + 3, hint, C_TEXT_DIM);
    roundRectBorder(LY.margin, LY.iy - 1, LY.w - 2 * LY.margin, LY.ih + 2, 4, C_SEP, C_BG);
}

// SSID list in the LEFT pane, over the menu rows (the log stays visible on the
// right). Returns the chosen index, -1 on Esc/F1/Left — the caller returns and
// runModal's repaint brings the menu rows back. Same key discipline as the nav
// (only the VK_MENU_* twins move, single steps wrap). Whatever was typed while
// the scan ran is drained first — a 5 s scan's typeahead must not land here.
// forget: F8 / Del on a row returns -2 - index (the Bluetooth device lists).
static int leftList(const char* title, const char* const* items, int n, bool forget = false) {
    if (n <= 0) return -1;
    const int rows = LY.body_rows;
    int sel = 0, top = 0;
    const int maxTop = n > rows ? n - rows : 0;

    auto drawIt = [&]() {
        const int ty = LY.body_y;
        fill(LY.lx, ty, LY.lw, LY.row_h, C_PANEL);
        int avail = LY.lw - 2 * LY.pad;
        if (n > rows) {
            char pos[16];
            snprintf(pos, sizeof(pos), "%d/%d", sel + 1, n);
            const int pw = textWidth(pos);
            text(LY.lx + LY.lw - LY.pad - pw, ty + 1, pos, C_TEXT_DIM);
            avail -= pw + LY.pad;
        }
        textClip(LY.lx + LY.pad, ty + 1, avail, title, C_WHITE);
        for (int r = 0; r < rows; r++) {
            const int i = top + r;
            const int y = paneRowY(r);
            const bool s = (i == sel);
            fill(LY.lx, y, LY.lw, LY.row_h, s ? C_SEL_BG : C_PANEL);
            if (i < n)
                textClip(LY.lx + LY.pad, y + 1, LY.lw - 2 * LY.pad, items[i],
                         s ? C_WHITE : C_TEXT);
        }
    };
    drawIt();
    paneFooter(forget ? SYM_UP SYM_DOWN " Move  " SYM_ENTER " Select  F8 Forget  Esc Back"
                      : SYM_UP SYM_DOWN " Move   " SYM_ENTER " Select   Esc / " SYM_LEFT " Back");

    auto kbd = ESPectrum::PS2Controller.keyboard();
    { fabgl::VirtualKeyItem d; while (kbd->virtualKeyAvailable()) kbd->getNextVirtualKey(&d); }
    fabgl::VirtualKeyItem k;
    while (1) {
        if (!kbd->virtualKeyAvailable()) { uiIdle(); continue; }
        if (!ESPectrum::readKbd(&k) || !k.down) continue;
        int ns = sel;
        switch (k.vk) {
            case fabgl::VK_MENU_UP:    ns = sel > 0 ? sel - 1 : n - 1; break;
            case fabgl::VK_MENU_DOWN:  ns = sel < n - 1 ? sel + 1 : 0; break;
            case fabgl::VK_PAGEUP:     ns = sel - rows; break;
            case fabgl::VK_PAGEDOWN:   ns = sel + rows; break;
            case fabgl::VK_MENU_HOME:
            case fabgl::VK_HOME:       ns = 0; break;
            case fabgl::VK_END:        ns = n - 1; break;
            case fabgl::VK_MENU_ENTER:
            case fabgl::VK_MENU_RIGHT: OSD::clickNoPause(); return sel;
            case fabgl::VK_ESCAPE: case fabgl::VK_F1:
            case fabgl::VK_MENU_LEFT:  OSD::clickNoPause(); return -1;
            case fabgl::VK_F8: case fabgl::VK_DELETE:
                if (forget) { OSD::clickNoPause(); return -2 - sel; }
                break;
            default: break;
        }
        if (ns < 0) ns = 0;
        if (ns > n - 1) ns = n - 1;
        if (ns == sel) continue;
        sel = ns;
        if (sel < top) top = sel;
        if (sel >= top + rows) top = sel - rows + 1;
        if (top > maxTop) top = maxTop;
        drawIt();
        OSD::clickNoPause();
    }
}

// The connect log: full lines in one packed ring (ink byte + text + NUL per
// record, oldest dropped when full), WRAPPED to the pane width at draw time so
// a 70-char +CWLAP reply is readable whole — continuation rows are indented one
// glyph. Tail-pinned while it fills, scrollable once the flow is done
// (wlogView; scrolling is in DISPLAY rows, so a wrapped line scrolls smoothly).
// Heap-allocated for the flow only (3 KB of .bss for a once-a-session dialog is
// not worth it); without the buffer the lines still land in the pane, clipped
// and unscrolled — the last row is overwritten once the pane is full.
struct WifiLog {
    enum { CAP = 3072, MAX_LINE = 120 };
    uint16_t used;                  // bytes of buf in use
    uint16_t n;                     // records
    char     buf[CAP];
};
static WifiLog*    s_wlog;
static uint8_t     s_wlog_row;      // fallback cursor when the buffer is missing
static int         s_wlog_top;      // first shown display row; -1 = follow the tail
static const char* s_wlog_title;
// Is the log pane actually on screen? A NULL s_wlog means only "no scrollback"
// (the buffer-less fallback draws straight into the pane), so it can NOT stand in
// for "the menu is gone" — that conflation is what let a late network callback
// paint text over the running machine's border after the menu had closed.
static bool        s_wlog_live;

// Characters per pane row, and per continuation row (one glyph of indent).
static inline int wlogCols() {
    const int c = (LY.rw - 2 * LY.pad) / glyphW();
    return c > 4 ? c : 4;
}

// Display rows a record of `len` characters takes at `cw` columns.
static inline int wlogRowsOf(int len, int cw) {
    if (len <= cw) return 1;
    return 1 + (len - cw + (cw - 2)) / (cw - 1);
}

static int wlogTotalRows() {
    const int cw = wlogCols();
    int rows = 0;
    for (const char* p = s_wlog->buf; p < s_wlog->buf + s_wlog->used; ) {
        const int len = (int)strlen(p + 1);
        rows += wlogRowsOf(len, cw);
        p += 2 + len;
    }
    return rows;
}

// Title + body from the buffer. The title carries "<last shown>/<total>" once
// the log outgrows the pane, so a scrolled view says where it is.
static void wlogDraw() {
    const int rows  = LY.body_rows;
    const int cw    = wlogCols();
    const int total = wlogTotalRows();
    const int maxTop = total > rows ? total - rows : 0;
    int first = s_wlog_top < 0 ? maxTop : s_wlog_top;
    if (first > maxTop) first = maxTop;
    if (first < 0) first = 0;

    char pos[16] = "";
    if (total > rows) {
        const int last = first + rows < total ? first + rows : total;
        snprintf(pos, sizeof(pos), "%d/%d", last, total);
    }
    paneTitle(s_wlog_title, pos);

    // Walk the records, skipping `first` display rows, painting `rows`.
    int row = 0, skip = first;
    char chunk[WifiLog::MAX_LINE + 1];
    for (const char* p = s_wlog->buf; p < s_wlog->buf + s_wlog->used && row < rows; ) {
        const UiColor ink = (UiColor)(uint8_t)p[0];
        const char* t = p + 1;
        const int len = (int)strlen(t);
        int off = 0, part = 0;
        while ((off < len || part == 0) && row < rows) {
            const int take = part == 0 ? cw : cw - 1;
            int c = len - off; if (c > take) c = take;
            if (skip > 0) { skip--; }
            else {
                memcpy(chunk, t + off, c); chunk[c] = 0;
                const int y = paneRowY(row);
                fill(LY.rx, y, LY.rw, LY.row_h, C_PANEL);
                text(LY.rx + LY.pad + (part ? glyphW() : 0), y + 1, chunk, ink);
                row++;
            }
            off += c; part++;
        }
        p += 2 + len;
    }
    for (; row < rows; row++) paneRow(row, "", C_TEXT);
}

// Called at start and after every modal box that covered the pane (the
// buffer-less fallback simply starts a fresh page).
static void wlogRepaint(const char* title) {
    s_wlog_title = title;
    if (s_wlog) { wlogDraw(); return; }
    paneTitle(title);
    paneClearBody();
    s_wlog_row = 0;
}

static void wlogBegin(const char* title) {
    s_wlog = nullptr;
    s_wlog_top = -1;
    s_wlog_live = true;
    if (getLargestAllocatable() > sizeof(WifiLog) + 2048)
        s_wlog = (WifiLog*)malloc(sizeof(WifiLog));
    if (s_wlog) { s_wlog->used = 0; s_wlog->n = 0; }
    wlogRepaint(title);
}

static void wlogEnd() {
    free(s_wlog);
    s_wlog = nullptr;
    s_wlog_live = false;   // nothing may paint the pane from here on
    ZiFiAT::setLog(nullptr);   // backstop: no exit path can leave the sink armed
}

static void wlogAdd(const char* s, UiColor ink) {
    if (!s_wlog_live) return;   // pane is gone — a late callback must not draw
    if (!s_wlog) {
        paneRow(s_wlog_row, s, ink);
        if (s_wlog_row + 1 < LY.body_rows) s_wlog_row++;
        return;
    }
    int len = (int)strlen(s);
    if (len > WifiLog::MAX_LINE) len = WifiLog::MAX_LINE;
    const int rec = 2 + len;
    while (s_wlog->used + rec > WifiLog::CAP && s_wlog->n) {   // drop the oldest
        const int old = 2 + (int)strlen(s_wlog->buf + 1);
        memmove(s_wlog->buf, s_wlog->buf + old, s_wlog->used - old);
        s_wlog->used -= old;
        s_wlog->n--;
    }
    char* d = s_wlog->buf + s_wlog->used;
    d[0] = (char)ink;
    memcpy(d + 1, s, len);
    d[1 + len] = 0;
    s_wlog->used += rec;
    s_wlog->n++;
    s_wlog_top = -1;                 // a new line always re-pins the tail
    wlogDraw();
}

// The closing wait: Up/Down/PgUp/PgDn/Home/End scroll the log (by display row),
// Enter/Esc/F1/Left leave (the queue is drained like uiWaitPageClose, for the
// same reason).
static void wlogView() {
    if (!s_wlog) { uiWaitPageClose(); return; }
    const int rows  = LY.body_rows;
    const int total = wlogTotalRows();
    const int maxTop = total > rows ? total - rows : 0;
    int top = maxTop;
    auto kbd = ESPectrum::PS2Controller.keyboard();
    fabgl::VirtualKeyItem k;
    while (1) {
        if (!kbd->virtualKeyAvailable()) { uiIdle(); continue; }
        if (!ESPectrum::readKbd(&k) || !k.down) continue;
        int nt = top;
        switch (k.vk) {
            case fabgl::VK_MENU_UP:    nt = top - 1; break;
            case fabgl::VK_MENU_DOWN:  nt = top + 1; break;
            case fabgl::VK_PAGEUP:     nt = top - rows; break;
            case fabgl::VK_PAGEDOWN:   nt = top + rows; break;
            case fabgl::VK_MENU_HOME:
            case fabgl::VK_HOME:       nt = 0; break;
            case fabgl::VK_END:        nt = maxTop; break;
            case fabgl::VK_MENU_ENTER:
            case fabgl::VK_ESCAPE: case fabgl::VK_F1:
            case fabgl::VK_MENU_LEFT: {
                fabgl::VirtualKeyItem d;
                while (kbd->virtualKeyAvailable()) kbd->getNextVirtualKey(&d);
                OSD::clickNoPause();
                return;
            }
            default: break;
        }
        if (nt < 0) nt = 0;
        if (nt > maxTop) nt = maxTop;
        if (nt == top) continue;
        top = nt;
        s_wlog_top = top;
        wlogDraw();
        OSD::clickNoPause();
    }
}

// ZiFiAT::log_cb: "ZiFiAT tx: AT+CWMODE=1" → "> AT+CWMODE=1" (dim),
// "ZiFiAT rx: WIFI CONNECTED" → "< WIFI CONNECTED". The password is already
// masked by ZiFiAT's atLog (tx line AND the ESP's echo of it).
static void wlogCb(const char* l) {
    char b[WifiLog::MAX_LINE + 1];
    if (strncmp(l, "ZiFiAT tx: ", 11) == 0)      { snprintf(b, sizeof(b), "> %s", l + 11); wlogAdd(b, C_TEXT_DIM); }
    else if (strncmp(l, "ZiFiAT rx: ", 11) == 0) { snprintf(b, sizeof(b), "< %s", l + 11); wlogAdd(b, C_TEXT); }
    else                                          wlogAdd(l, C_TEXT);
}

void act_wifi() {
#if HOST_BUILD
    // A PC: the OS owns WiFi; the firmware just uses its connection.
    {
        netStatusInvalidate();
        netStatusRefresh();
        char m[64];
        if (s_netConn) snprintf(m, sizeof m, " PC network: %s ", ZiFiAT::current_ip.c_str());
        else snprintf(m, sizeof m, " The PC has no network ");
        uiToast(m, !s_netConn, 2500);
        return;
    }
#endif
    if (Config::wifi_enabled) {
        netStatusRefresh();
        char q[96];
        if (s_netConn)
            snprintf(q, sizeof(q), "%s  %s\nDisconnect?",
                     ZiFiAT::current_ssid.c_str(), ZiFiAT::current_ip.c_str());
        else
            snprintf(q, sizeof(q), "Turn WiFi off?");
        if (!uiConfirm(q, TXT_NET_WIFI)) return;
        ZiFiAT::disconnect();
        // Clear the cached association even if CWQAP was never acked. "WiFi off" is
        // unambiguous, and a stale `connected` is what keeps netStatusRefresh()
        // issuing AT+CWJAP?/AT+CIFSR on every invalidation — onto a link that may
        // now have something other than an ESP on it (the NIC survives this now).
        ZiFiAT::connected = false;
        ZiFiAT::current_ssid.clear();
        ZiFiAT::current_ip.clear();
        Config::wifi_enabled = false;
        // The NIC SURVIVES this. It is the guest's serial port, not a layer on top
        // of WiFi, and switching WiFi off is precisely how the user asks for a UART
        // nothing in the firmware writes to. Turning it off here used to make that
        // configuration unreachable from the menu.
        // Keep the link up for it, too: deinit() would take the guest's UART down.
        if (!ZiFiAT::connected && !Config::zifi_enabled) ZiFi::deinit();
        Config::saveWifiConfig();
        netStatusInvalidate();
        uiToast(MSG_WIFI_DISCONNECTED, false, 1500);
        return;
    }

    // Scan → pick SSID → password → connect (→ SNTP when the RTC is on). The AT
    // dialog of every step streams into the right pane; the SSID list takes the
    // left pane and only the password prompt is a modal box over both.
    gfxResumePalette();
    wlogBegin(TXT_NET_WIFI);
    paneFooter("Esc Cancel");
    // The chrome repaint after the password box brings the menu rows back on the
    // left and redraws the right pane as "Enter to open" — the log is painted
    // back over it.
    auto restorePane = [&]() {
        drawFrameOnce();
        markDirty(D_ALL);
        flushDirty();
        wlogRepaint(TXT_NET_WIFI);
    };

    ZiFiAT::setLog(wlogCb);            // the AT exchange, passwords masked at the source
    wlogAdd("Scanning for networks...", C_WHITE);
    // Heap, not the core stack (24 std::strings under do_OSD overflowed it in the
    // classic flow) and not a static (576 B of .bss for every session).
    std::vector<string> nets(24);
    const int n = ZiFiAT::scan(nets.data(), 24);
    char m[72];
    if (n <= 0) {
        ZiFiAT::setLog(nullptr);
        wlogAdd(TXT_MSG_NO_NETS, C_ICON_R);
        paneFooter(SYM_UP SYM_DOWN " Scroll   " SYM_ENTER " / Esc Back");
        wlogView();
        wlogEnd();
        return;
    }
    snprintf(m, sizeof(m), "Found %d network%s", n, n == 1 ? "" : "s");
    wlogAdd(m, C_ACCENT);

    const char* items[24];
    for (int i = 0; i < n; i++) items[i] = nets[i].c_str();
    const int sel = leftList(TXT_NET_PICK_TITLE, items, n);
    if (sel < 0) { ZiFiAT::setLog(nullptr); wlogEnd(); return; }

    string pass;
    char pt[64];
    // Masked like the classic box; TAB toggles reveal (handled by uiEditLine).
    snprintf(pt, sizeof(pt), "Password for %.24s  (TAB shows)", nets[sel].c_str());
    const bool ok = uiPrompt(pt, pass, 64, true);
    if (!ok) { ZiFiAT::setLog(nullptr); wlogEnd(); return; }
    restorePane();

    paneFooter(MSG_WIFI_CONNECTING);
    snprintf(m, sizeof(m), "Connecting to %.40s", nets[sel].c_str());
    wlogAdd(m, C_WHITE);
    const ZiFiAT::Status cst = ZiFiAT::connect(nets[sel], pass);
    string when;
    if (cst == ZiFiAT::OK && Config::rtc_enabled) {
        wlogAdd("Syncing time (SNTP)...", C_WHITE);
        ZiFiAT::syncTime(Config::wifi_tz, when);
    }
    ZiFiAT::setLog(nullptr);
    if (cst == ZiFiAT::OK) {
        Config::wifi_ssid = nets[sel];
        Config::wifi_pass = pass;
        Config::wifi_enabled = true;
        Config::saveWifiConfig();
        netStatusInvalidate();
        snprintf(m, sizeof(m), "%s  %s", MSG_WIFI_CONNECTED, ZiFiAT::current_ip.c_str());
        wlogAdd(m, C_ACCENT);
        if (!when.empty()) {
            snprintf(m, sizeof(m), "Time: %s", when.c_str());
            wlogAdd(m, C_TEXT);
        }
    } else {
        wlogAdd(cst == ZiFiAT::TIMEOUT ? MSG_WIFI_CONNECT_ERR ": timeout" : MSG_WIFI_CONNECT_ERR,
                C_ICON_R);
    }
    paneFooter(SYM_UP SYM_DOWN " Scroll   " SYM_ENTER " / Esc Back");
    wlogView();
    wlogEnd();
}

// Same pane log as the WiFi connect: the SNTP exchange is up to eight
// AT+CIPSNTPTIME? polls answered with 1970 until the ESP has synced — seeing
// them is what explains the wait (and a failure) that the old mute "Syncing..."
// box hid.
void act_sntp() {
    gfxResumePalette();
    wlogBegin(TXT_NET_SYNC);
    paneFooter(MSG_RTC_SYNCING);
    char m[72];
    snprintf(m, sizeof(m), "SNTP pool.ntp.org  UTC%+d", Config::wifi_tz);
    wlogAdd(m, C_WHITE);
    ZiFiAT::setLog(wlogCb);
    string when;
    const ZiFiAT::Status st = ZiFiAT::syncTime(Config::wifi_tz, when);
    ZiFiAT::setLog(nullptr);
    if (st == ZiFiAT::OK) {
        snprintf(m, sizeof(m), "%s  %s", MSG_RTC_SYNCED, when.c_str());
        wlogAdd(m, C_ACCENT);
    } else {
        wlogAdd(MSG_RTC_SYNC_ERR, C_ICON_R);
    }
    paneFooter(SYM_UP SYM_DOWN " Scroll   " SYM_ENTER " / Esc Back");
    wlogView();
    wlogEnd();
}

#if PICOSPECCY_WIFI
// ── Bluetooth > Audio / Input ─────────────────────────────────────────────────
// Each is a level listing the devices already added (most recent first) plus an
// "Add new..." row. Enter on a device connects / disconnects it, F8 forgets it;
// "Add new..." searches and lists what it finds in the RIGHT pane as it finds it,
// and the device picked there is paired and connected. Everything the radio says
// goes into the right-pane log the WiFi flows use.
static void btLogCb(const char* l) { wlogAdd(l, C_TEXT); }

static const int32_t BT_TAG_ADD = 100;

static void btAddrStr(const uint8_t* a, char* out, int cap) {
    snprintf(out, cap, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static void btDone() {
    BtHost::setLog(nullptr);
    paneFooter(SYM_UP SYM_DOWN " Scroll   " SYM_ENTER " / Esc Back");
    wlogView();
    wlogEnd();
}

// Wait for an asynchronous connect, Esc cancels. Log open, sink armed.
static void btAudioWait() {
    paneFooter("Esc Cancel");
    auto kbd = ESPectrum::PS2Controller.keyboard();
    fabgl::VirtualKeyItem k;
    const uint64_t t0 = time_us_64();
    while (BtHost::audioState() == BtHost::A_CONNECTING) {
        uiIdle(2);
        if (time_us_64() - t0 > 25000000ull) { wlogAdd("Timed out.", C_ICON_R); BtHost::audioDisconnect(); break; }
        if (kbd->virtualKeyAvailable() && ESPectrum::readKbd(&k) && k.down &&
            (k.vk == fabgl::VK_ESCAPE || k.vk == fabgl::VK_F1)) {
            wlogAdd("Cancelled.", C_ICON_R);
            BtHost::audioDisconnect();
            break;
        }
    }
    if (BtHost::audioState() == BtHost::A_STREAMING) wlogAdd("Playing through Bluetooth.", C_ACCENT);
    else if (BtHost::audioState() == BtHost::A_FAILED) wlogAdd("Could not connect.", C_ICON_R);
}

static void btInputWait() {
    paneFooter("Esc Cancel");
    auto kbd = ESPectrum::PS2Controller.keyboard();
    fabgl::VirtualKeyItem k;
    const uint64_t t0 = time_us_64();
    // Pairing a keyboard can mean typing a passkey on it: allow a minute.
    while (BtHost::inputState() == BtHost::I_CONNECTING) {
        uiIdle(2);
        if (time_us_64() - t0 > 60000000ull) { wlogAdd("Timed out.", C_ICON_R); BtHost::inputDisconnect(); break; }
        if (kbd->virtualKeyAvailable() && ESPectrum::readKbd(&k) && k.down &&
            (k.vk == fabgl::VK_ESCAPE || k.vk == fabgl::VK_F1)) {
            wlogAdd("Cancelled.", C_ICON_R);
            BtHost::inputDisconnect();
            break;
        }
    }
    if (BtHost::inputState() == BtHost::I_READY) wlogAdd("Connected.", C_ACCENT);
    else if (BtHost::inputState() == BtHost::I_FAILED) wlogAdd("Could not connect.", C_ICON_R);
}

// Does a found device belong in this list? Audio: the Audio major class — or, when
// the search is over and found none, any classic device (some sinks report a
// generic class). Input: keyboards, mice and pads, classic or LE.
static bool btWanted(const BtHost::Dev& d, bool input, bool anyClassic) {
    if (input) return BtHost::isHid(d);
    return !d.le && (anyClassic || BtHost::isAudio(d));
}

// "Add new": search, and list what turns up in the right pane while the search
// runs (the left pane keeps the device list with the cursor on "Add new..."). The
// log is already open (it shows the radio coming up). 1 = *out picked, 0 = Esc,
// -1 = the radio did not come up (the log says why).
static int btPickFound(const char* title, bool input, BtHost::Dev* out) {
    static const int MAXI = 24;
    if (!BtHost::scanBegin(12, !input)) return -1;
    BtHost::setLog(nullptr);                       // the list owns the pane now

    char labels[MAXI][44];
    uint8_t addrs[MAXI][6];
    int idx[MAXI];
    int n = 0, sel = 0, top = 0;
    uint8_t selAddr[6] = {0};
    bool haveSel = false, anyClassic = false;
    uint32_t drawnSig = 0xFFFFFFFFu;

    auto rebuild = [&]() {
        n = 0;
        for (int i = 0; i < BtHost::devCount() && n < MAXI; i++) {
            const BtHost::Dev* d = BtHost::dev(i);
            if (!btWanted(*d, input, anyClassic)) continue;
            char a[20];
            btAddrStr(d->addr, a, sizeof(a));
            snprintf(labels[n], sizeof(labels[n]), "%s%s", input && d->le ? "LE " : "",
                     d->name[0] ? d->name : a);
            memcpy(addrs[n], d->addr, 6);
            idx[n] = i;
            n++;
        }
        // Keep the cursor on the same device while the list grows.
        int ns = 0;
        if (haveSel)
            for (int i = 0; i < n; i++) if (memcmp(addrs[i], selAddr, 6) == 0) { ns = i; break; }
        sel = n ? ns : 0;
        if (n) { memcpy(selAddr, addrs[sel], 6); haveSel = true; }
    };
    auto sig = [&]() {
        uint32_t h = 2166136261u ^ (uint32_t)n ^ ((uint32_t)sel << 8) ^ ((uint32_t)top << 16) ^
                     (BtHost::scanBusy() ? 0x80000000u : 0);
        for (int i = 0; i < n; i++)
            for (const char* p = labels[i]; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
        return h;
    };
    auto drawIt = [&]() {
        const int rows = LY.body_rows;
        if (sel < top) top = sel;
        if (sel >= top + rows) top = sel - rows + 1;
        const uint32_t s = sig();
        if (s == drawnSig) return;
        drawnSig = s;
        char right[24];
        if (BtHost::scanBusy()) snprintf(right, sizeof(right), "searching...");
        else snprintf(right, sizeof(right), "%d found", n);
        paneTitle(title, right);
        for (int r = 0; r < rows; r++) {
            const int i = top + r;
            const int y = paneRowY(r);
            if (i >= n) {
                fill(LY.rx, y, LY.rw, LY.row_h, C_PANEL);
                if (n == 0 && r == 0)
                    textClip(LY.rx + LY.pad, y + 1, LY.rw - 2 * LY.pad,
                             BtHost::scanBusy() ? "Searching..." : "Nothing found",
                             C_TEXT_DIM);
                continue;
            }
            const bool s1 = i == sel;
            fill(LY.rx, y, LY.rw, LY.row_h, s1 ? C_SEL_BG : C_PANEL);
            const char* tag = BtHost::isKnown(input, addrs[i]) ? "added" : nullptr;
            int avail = LY.rw - 2 * LY.pad;
            if (tag) {
                const int tw = textWidth(tag);
                text(LY.rx + LY.rw - LY.pad - tw, y + 1, tag, s1 ? C_WHITE : C_TEXT_DIM);
                avail -= tw + LY.pad;
            }
            textClip(LY.rx + LY.pad, y + 1, avail, labels[i], s1 ? C_WHITE : C_TEXT);
        }
    };
    bool footBusy = true;
    auto footer = [&]() {
        footBusy = BtHost::scanBusy();
        paneFooter(footBusy ? SYM_UP SYM_DOWN " Move  " SYM_ENTER " Add  Esc Back"
                            : SYM_UP SYM_DOWN " Move  " SYM_ENTER " Add  F5 Search again  Esc Back");
    };

    rebuild();
    drawIt();
    footer();
    auto kbd = ESPectrum::PS2Controller.keyboard();
    { fabgl::VirtualKeyItem d; while (kbd->virtualKeyAvailable()) kbd->getNextVirtualKey(&d); }
    fabgl::VirtualKeyItem k;
    uint64_t lastRefresh = time_us_64();
    while (1) {
        if (!kbd->virtualKeyAvailable()) {
            uiIdle(2);
            const bool busy = BtHost::scanBusy();
            if (!busy && !input && !anyClassic) {
                // Search over: if it found no audio device, offer every classic one.
                bool none = true;
                for (int i = 0; i < BtHost::devCount() && none; i++)
                    if (btWanted(*BtHost::dev(i), false, false)) none = false;
                if (none) anyClassic = true;
            }
            if (time_us_64() - lastRefresh > 300000ull || busy != footBusy) {
                lastRefresh = time_us_64();
                rebuild();
                drawIt();
                if (busy != footBusy) footer();
            }
            continue;
        }
        if (!ESPectrum::readKbd(&k) || !k.down) continue;
        int ns = sel;
        switch (k.vk) {
            case fabgl::VK_MENU_UP:    ns = n ? (sel > 0 ? sel - 1 : n - 1) : 0; break;
            case fabgl::VK_MENU_DOWN:  ns = n ? (sel < n - 1 ? sel + 1 : 0) : 0; break;
            case fabgl::VK_PAGEUP:     ns = sel - LY.body_rows; break;
            case fabgl::VK_PAGEDOWN:   ns = sel + LY.body_rows; break;
            case fabgl::VK_MENU_HOME:
            case fabgl::VK_HOME:       ns = 0; break;
            case fabgl::VK_END:        ns = n - 1; break;
            case fabgl::VK_MENU_ENTER:
            case fabgl::VK_MENU_RIGHT:
                if (!n) break;
                OSD::clickNoPause();
                if (BtHost::scanBusy()) BtHost::scanStop();
                *out = *BtHost::dev(idx[sel]);
                return 1;
            case fabgl::VK_F5:
                if (BtHost::scanBusy()) break;
                OSD::clickNoPause();
                anyClassic = false;
                haveSel = false;
                if (BtHost::scanBegin(12, !input)) { rebuild(); drawnSig = 0xFFFFFFFFu; drawIt(); footer(); }
                break;
            case fabgl::VK_ESCAPE: case fabgl::VK_F1:
            case fabgl::VK_MENU_LEFT:
                OSD::clickNoPause();
                if (BtHost::scanBusy()) BtHost::scanStop();
                return 0;
            default: break;
        }
        if (ns < 0) ns = 0;
        if (ns > n - 1) ns = n - 1;
        if (n == 0 || ns == sel) continue;
        sel = ns;
        memcpy(selAddr, addrs[sel], 6);
        haveSel = true;
        drawIt();
        OSD::clickNoPause();
    }
}

// The "Add new" flow end to end: log, search + pick, pair + connect.
static void btAddNew(bool input) {
    const char* title = input ? TXT_BT_INPUT : TXT_BT_AUDIO;
    gfxResumePalette();
    wlogBegin(title);
    BtHost::setLog(btLogCb);
    wlogAdd(input ? "Put the device in pairing mode." : "Put the headphones in pairing mode.", C_TEXT_DIM);
    paneFooter("Esc Back");
    BtHost::Dev d;
    const int got = btPickFound(title, input, &d);
    if (got == 0) { BtHost::setLog(nullptr); wlogEnd(); return; }
    if (got < 0) { btDone(); return; }             // the radio did not come up: show why
    wlogRepaint(title);
    BtHost::setLog(btLogCb);
    if (input) {
        if (BtHost::inputConnect(d)) btInputWait();
    } else {
        char a[20], name[32];
        btAddrStr(d.addr, a, sizeof(a));
        snprintf(name, sizeof(name), "%s", d.name[0] ? d.name : a);
        if (BtHost::audioConnect(d.addr, name)) btAudioWait();
    }
    btDone();
}

// Connect an added device (Enter on its row), or disconnect it if it is the one.
static void btUseKnown(bool input, const BtHost::Known& kn) {
    const char* title = input ? TXT_BT_INPUT : TXT_BT_AUDIO;
    gfxResumePalette();
    if (BtHost::connectedTo(input, kn.addr)) {
        char q[72];
        snprintf(q, sizeof(q), "%s\nDisconnect?", kn.name);
        if (uiConfirm(q, title)) { if (input) BtHost::inputDisconnect(); else BtHost::audioDisconnect(); }
        return;
    }
    wlogBegin(title);
    BtHost::setLog(btLogCb);
    if (input) {
        BtHost::Dev d = {};
        memcpy(d.addr, kn.addr, 6);
        snprintf(d.name, sizeof(d.name), "%s", kn.name);
        d.le = kn.le;
        d.addrType = kn.addrType;
        wlogAdd(kn.le ? "Move it or press a key so that it advertises."
                      : "Press a key on it to wake it up.", C_TEXT_DIM);
        if (BtHost::inputConnect(d)) btInputWait();
    } else {
        if (BtHost::audioConnect(kn.addr, kn.name)) btAudioWait();
    }
    btDone();
}

// The lists as the level last built them: the right pane's details read these
// (once a second) instead of the card.
// They and s_btTape (Tape in) live in one heap block taken the first time a
// Bluetooth list is built, not in .bss (2026-11-21: ~1 KB a session that never
// opens these menus). No heap -> the lists show only their "Add" rows.
struct BtUiLists {
    BtHost::Known known[2][BtHost::KNOWN_MAX];
    BtHost::Known tape[BtHost::KNOWN_MAX];
};
static BtUiLists* s_btLists = nullptr;
static BtUiLists* btLists() {
    if (!s_btLists) s_btLists = (BtUiLists*)tryCalloc(sizeof(BtUiLists));
    return s_btLists;
}
static int s_btN[2];

// Right-pane details of the row under the cursor (DynRows::info).
static uint8_t btInfo(bool input, int32_t tag, int line, char* label, char* value) {
    const int L = NM_DYN_LABEL_LEN, V = NM_DYN_VALUE_LEN;
    if (tag == BT_TAG_ADD) {
        static const char* const kAdd[] = {
            "Add a new device",
            input ? "Keyboards, mice, gamepads," : "Headphones and speakers,",
            input ? "classic or BLE." : "classic Bluetooth.",
            "",
            SYM_ENTER " Search",
        };
        static const uint8_t kSt[] = { DYN_INFO_HEAD, DYN_INFO_HINT, DYN_INFO_HINT, DYN_INFO_BLANK, DYN_INFO_HINT };
        if (line < 0 || line >= (int)(sizeof(kSt))) return DYN_INFO_END;
        snprintf(label, L, "%s", kAdd[line]);
        return kSt[line];
    }
    const int k = input ? 1 : 0;
    if (tag < 0 || tag >= s_btN[k]) return DYN_INFO_END;
    const BtHost::Known& d = s_btLists->known[k][tag];   // s_btN > 0: built
    const bool conn = BtHost::connectedTo(input, d.addr);
    const BtHost::InputInfo* ii = (input && conn) ? BtHost::inputInfo() : nullptr;
    BtHost::AudioInfo ai;
    const bool aon = !input && conn && BtHost::audioInfo(ai);

    // Build the line list on the fly: line N is the N-th line that applies.
    int n = 0;
    auto field = [&](const char* l, const char* v) -> bool {
        if (n++ != line) return false;
        snprintf(label, L, "%s", l); snprintf(value, V, "%s", v); return true;
    };
    char b[24];
    if (n++ == line) { snprintf(label, L, "%s", d.name[0] ? d.name : "(no name)"); return DYN_INFO_HEAD; }
    btAddrStr(d.addr, b, sizeof(b));
    if (field("MAC", b)) return DYN_INFO_FIELD;
    if (field("Type", input ? (d.le ? "BLE" : "Classic") : "Classic (A2DP)")) return DYN_INFO_FIELD;
    const char* st = "not connected";
    if (conn) {
        const bool busy = input ? BtHost::inputState() == BtHost::I_CONNECTING
                                : BtHost::audioState() == BtHost::A_CONNECTING;
        st = busy ? "connecting" : (input ? "connected" : "playing");
    }
    if (field("State", st)) return DYN_INFO_FIELD;
    if (ii) {
        if (ii->kind[0] && field("Kind", ii->kind)) return DYN_INFO_FIELD;
        if (d.le) {
            if (ii->battery >= 0) snprintf(b, sizeof(b), "%d%%", ii->battery);
            else snprintf(b, sizeof(b), "-");
            if (field("Battery", b)) return DYN_INFO_FIELD;
        }
        if (ii->maker[0] && field("Maker", ii->maker)) return DYN_INFO_FIELD;
        if (ii->model[0] && field("Model", ii->model)) return DYN_INFO_FIELD;
        if (ii->fw[0] && field("Firmware", ii->fw)) return DYN_INFO_FIELD;
    }
    if (aon) {
        snprintf(b, sizeof(b), "SBC %d.%d kHz", ai.fs / 1000, (ai.fs % 1000) / 100);
        if (field("Codec", b)) return DYN_INFO_FIELD;
        snprintf(b, sizeof(b), "%d %s", ai.bitpool, ai.joint ? "joint" : "stereo");
        if (field("Bitpool", b)) return DYN_INFO_FIELD;
    }
    if (n++ == line) return DYN_INFO_BLANK;
    if (n++ == line) { snprintf(label, L, "%s", conn ? SYM_ENTER " Disconnect" : SYM_ENTER " Connect"); return DYN_INFO_HINT; }
    if (n++ == line) { snprintf(label, L, "F8  Forget"); return DYN_INFO_HINT; }
    return DYN_INFO_END;
}
static uint8_t btInfoAudio(int32_t t, int l, char* a, char* v) { return btInfo(false, t, l, a, v); }
static uint8_t btInfoInput(int32_t t, int l, char* a, char* v) { return btInfo(true, t, l, a, v); }

static void btBuild(DynRows& r, bool input) {
    BtUiLists* bl = btLists();
    BtHost::Known* l = bl ? bl->known[input ? 1 : 0] : nullptr;
    const int n = l ? BtHost::known(input, l, BtHost::KNOWN_MAX) : 0;
    s_btN[input ? 1 : 0] = n;
    r.info = input ? btInfoInput : btInfoAudio;
    for (int i = 0; i < n; i++) {
        const char* v = nullptr;
        if (BtHost::connectedTo(input, l[i].addr)) {
            const bool busy = input ? BtHost::inputState() == BtHost::I_CONNECTING
                                    : BtHost::audioState() == BtHost::A_CONNECTING;
            v = busy ? "connecting" : (input ? "connected" : "playing");
        }
        char a[20];
        btAddrStr(l[i].addr, a, sizeof(a));
        char lbl[NM_DYN_LABEL_LEN];
        snprintf(lbl, sizeof(lbl), "%s%s", input && l[i].le ? "LE " : "", l[i].name[0] ? l[i].name : a);
        r.add(lbl, v, i, false);
    }
    r.add("Add new...", nullptr, BT_TAG_ADD, false);
}

static void btKey(bool input, int32_t tag, uint8_t key) {
    if (tag == BT_TAG_ADD) { if (key == 0) btAddNew(input); return; }
    BtHost::Known l[BtHost::KNOWN_MAX];
    const int n = BtHost::known(input, l, BtHost::KNOWN_MAX);
    if (tag < 0 || tag >= n) return;
    if (key == 0) { btUseKnown(input, l[tag]); return; }
    if (key == 8) {
        char q[72];
        snprintf(q, sizeof(q), "Forget %s?", l[tag].name);
        if (uiConfirm(q, input ? TXT_BT_INPUT : TXT_BT_AUDIO)) BtHost::forget(l[tag].addr);
    }
}

void bt_buildAudio(DynRows& r)              { btBuild(r, false); }
void bt_buildInput(DynRows& r)              { btBuild(r, true); }
void bt_keyAudio(int32_t tag, uint8_t key)  { btKey(false, tag, key); }
void bt_keyInput(int32_t tag, uint8_t key)  { btKey(true, tag, key); }

// ── Bluetooth > Tape in ────────────────────────────────────────────────────────
// (docs/bt-tape-plan.md) The board as a Bluetooth speaker for a phone that plays a
// tape's sound; while it plays, the deck loads it live (Tape_BT.cpp). Same shape as
// Audio out / Input: the phones that played before, then "Pair new...". Enter on a
// phone listens and calls it; on the connected one, disconnects. "Pair new" makes
// the board visible until Esc. While listening with no phone, a "Stop listening"
// row heads the list. Listening goes on in the background: Esc, LOAD "", Play.
static const int32_t BT_TAG_STOP = 101;
static int s_btTapeN = 0;

static const char* btTapeStateStr(const uint8_t* addr) {
    if (!BtHost::tapeConnectedTo(addr)) return nullptr;
    return BtHost::tapeState() == BtHost::T_STREAMING ? "playing" : "connected";
}

// The row of the Tape menu and the BT list's status: off / listening / phone / playing.
const char* vl_btTape() {
    switch (BtHost::tapeState()) {
        case BtHost::T_LISTEN:    return BtHost::tapeConnecting() ? "calling" : "listening";
        case BtHost::T_CONNECTED: return BtHost::tapeName();
        case BtHost::T_STREAMING: return "playing";
        default:                  return "off";
    }
}

static uint8_t btTapeInfo(int32_t tag, int line, char* label, char* value) {
    const int L = NM_DYN_LABEL_LEN, V = NM_DYN_VALUE_LEN;
    if (tag == BT_TAG_ADD || tag == BT_TAG_STOP) {
        static const char* const kAdd[] = {
            "Pair a phone", "The board shows up as the", "speaker \"Pico-Speccy\". Pair it,",
            "then LOAD \"\" and play the", "tape's WAV / MP3 on the phone.", "", SYM_ENTER " Pair",
        };
        static const char* const kStop[] = {
            "Listening", "A paired phone can play to", "\"Pico-Speccy\" now.", "",
            SYM_ENTER " Stop listening",
        };
        static const uint8_t kStA[] = { DYN_INFO_HEAD, DYN_INFO_HINT, DYN_INFO_HINT, DYN_INFO_HINT,
                                        DYN_INFO_HINT, DYN_INFO_BLANK, DYN_INFO_HINT };
        static const uint8_t kStS[] = { DYN_INFO_HEAD, DYN_INFO_HINT, DYN_INFO_HINT, DYN_INFO_BLANK,
                                        DYN_INFO_HINT };
        const bool add = tag == BT_TAG_ADD;
        if (line < 0 || line >= (add ? (int)sizeof(kStA) : (int)sizeof(kStS))) return DYN_INFO_END;
        snprintf(label, L, "%s", add ? kAdd[line] : kStop[line]);
        return add ? kStA[line] : kStS[line];
    }
    if (tag < 0 || tag >= s_btTapeN) return DYN_INFO_END;
    const BtHost::Known& d = s_btLists->tape[tag];   // s_btTapeN > 0: built
    const bool conn = BtHost::tapeConnectedTo(d.addr);
    BtHost::TapeInfo ti;
    const bool cfg = conn && BtHost::tapeInfo(ti);
    int n = 0;
    auto field = [&](const char* l, const char* v) -> bool {
        if (n++ != line) return false;
        snprintf(label, L, "%s", l); snprintf(value, V, "%s", v); return true;
    };
    char b[24];
    if (n++ == line) { snprintf(label, L, "%s", d.name[0] ? d.name : "(no name)"); return DYN_INFO_HEAD; }
    btAddrStr(d.addr, b, sizeof(b));
    if (field("MAC", b)) return DYN_INFO_FIELD;
    if (field("Type", "Phone (A2DP in)")) return DYN_INFO_FIELD;
    const char* st = conn ? btTapeStateStr(d.addr) : "not connected";
    if (field("State", st)) return DYN_INFO_FIELD;
    if (cfg) {
        snprintf(b, sizeof(b), "SBC %d.%d kHz", ti.fs / 1000, (ti.fs % 1000) / 100);
        if (field("Codec", b)) return DYN_INFO_FIELD;
        snprintf(b, sizeof(b), "%u..%u", (unsigned)ti.bpMin, (unsigned)ti.bpMax);
        if (ti.bpMax && field("Bitpool", b)) return DYN_INFO_FIELD;   // 0 = not known (the PC build)
        if (BtHost::tapeState() == BtHost::T_STREAMING) {
            snprintf(b, sizeof(b), "%u%%", (unsigned)ti.peakPct);
            if (field("Level", b)) return DYN_INFO_FIELD;
            snprintf(b, sizeof(b), "%u", (unsigned)Tape::BT_Blocks());
            if (field("Blocks", b)) return DYN_INFO_FIELD;
            snprintf(b, sizeof(b), "%u", (unsigned)ti.lost);
            if (field("Lost pkts", b)) return DYN_INFO_FIELD;
        }
    }
    if (n++ == line) return DYN_INFO_BLANK;
    if (n++ == line) { snprintf(label, L, "%s", conn ? SYM_ENTER " Disconnect" : SYM_ENTER " Connect"); return DYN_INFO_HINT; }
    if (n++ == line) { snprintf(label, L, "F8  Forget"); return DYN_INFO_HINT; }
    return DYN_INFO_END;
}

void bt_buildTape(DynRows& r) {
    BtUiLists* bl = btLists();
    BtHost::Known* s_btTape = bl ? bl->tape : nullptr;
    s_btTapeN = s_btTape ? BtHost::tapeKnown(s_btTape, BtHost::KNOWN_MAX) : 0;
    r.info = btTapeInfo;
    if (BtHost::tapeState() == BtHost::T_LISTEN)
        r.add("Stop listening", vl_btTape(), BT_TAG_STOP, false);
    for (int i = 0; i < s_btTapeN; i++) {
        char a[20];
        btAddrStr(s_btTape[i].addr, a, sizeof(a));
        r.add(s_btTape[i].name[0] ? s_btTape[i].name : a, btTapeStateStr(s_btTape[i].addr), i, false);
    }
    r.add("Pair new...", nullptr, BT_TAG_ADD, false);
}

// The pairing page: visible as "Pico-Speccy" until a phone connects or Esc.
static void btTapePair() {
    gfxResumePalette();
    wlogBegin(TXT_BT_TAPE);
    BtHost::setLog(btLogCb);
    if (!BtHost::tapeListen(true)) { btDone(); return; }
    BtHost::tapePairing(true);
    wlogAdd("On the phone: Bluetooth settings, pair \"Pico-Speccy\".", C_TEXT_DIM);
    wlogAdd("Then type LOAD \"\" and play the tape's WAV / MP3", C_TEXT_DIM);
    wlogAdd("on the phone. It loads in real time.", C_TEXT_DIM);
    paneFooter("Esc Back");
    auto kbd = ESPectrum::PS2Controller.keyboard();
    fabgl::VirtualKeyItem k;
    bool announced = false;
    for (;;) {
        uiIdle(2);
        if (!announced && BtHost::tapeState() >= BtHost::T_CONNECTED) {
            announced = true;
            BtHost::tapePairing(false);
            wlogAdd("Paired. Esc, LOAD \"\" and press Play on the phone.", C_ACCENT);
        }
        if (kbd->virtualKeyAvailable() && ESPectrum::readKbd(&k) && k.down &&
            (k.vk == fabgl::VK_ESCAPE || k.vk == fabgl::VK_F1))
            break;
    }
    BtHost::tapePairing(false);
    btDone();
}

// Listen and call a phone that paired before; wait (Esc cancels) for it to answer.
static void btTapeUse(const BtHost::Known& kn) {
    gfxResumePalette();
    wlogBegin(TXT_BT_TAPE);
    BtHost::setLog(btLogCb);
    if (!BtHost::tapeConnect(kn.addr, kn.name)) { btDone(); return; }
    paneFooter("Esc Back");
    auto kbd = ESPectrum::PS2Controller.keyboard();
    fabgl::VirtualKeyItem k;
    // Wait for the PHONE, not only for our call: when the call cannot be placed (or the
    // phone ignores it) the phone may still connect by itself, and the page used to say
    // "Listening" and freeze while it did (owner 2026-11-21: with a speaker on, the
    // connect was not visible). The BtHost log keeps feeding the pane meanwhile.
    const uint64_t t0 = time_us_64();
    bool hinted = false;
    while (BtHost::tapeState() == BtHost::T_LISTEN) {
        uiIdle(2);
        if (!hinted && !BtHost::tapeConnecting()) {
            wlogAdd("Waiting: or play from the phone to \"Pico-Speccy\". Esc leaves it listening.", C_TEXT_DIM);
            hinted = true;
        }
        if (time_us_64() - t0 > 30000000ull) break;
        if (kbd->virtualKeyAvailable() && ESPectrum::readKbd(&k) && k.down &&
            (k.vk == fabgl::VK_ESCAPE || k.vk == fabgl::VK_F1))
            break;
    }
    if (BtHost::tapeState() >= BtHost::T_CONNECTED)
        wlogAdd("Connected. Esc, LOAD \"\" and press Play on the phone.", C_ACCENT);
    else
        wlogAdd("Listening: play from the phone to \"Pico-Speccy\".", C_TEXT_DIM);
    btDone();
}

void bt_keyTape(int32_t tag, uint8_t key) {
    if (tag == BT_TAG_ADD) { if (key == 0) btTapePair(); return; }
    if (tag == BT_TAG_STOP) { if (key == 0) BtHost::tapeListen(false); return; }
    BtHost::Known l[BtHost::KNOWN_MAX];
    const int n = BtHost::tapeKnown(l, BtHost::KNOWN_MAX);
    if (tag < 0 || tag >= n) return;
    if (key == 0) {
        if (BtHost::tapeConnectedTo(l[tag].addr)) {
            char q[72];
            snprintf(q, sizeof(q), "%s\nDisconnect and stop listening?", l[tag].name);
            if (uiConfirm(q, TXT_BT_TAPE)) BtHost::tapeListen(false);
            return;
        }
        btTapeUse(l[tag]);
        return;
    }
    if (key == 8) {
        char q[72];
        snprintf(q, sizeof(q), "Forget %s?", l[tag].name);
        if (uiConfirm(q, TXT_BT_TAPE)) BtHost::forget(l[tag].addr);
    }
}

// Storage > Tape > Bluetooth: off -> the most recent phone (or pairing when there is
// none); on -> stop listening.
void act_tapeBt() {
    if (BtHost::tapeState() != BtHost::T_OFF) {
        gfxResumePalette();
        if (uiConfirm("Stop the Bluetooth tape?", TXT_TAPE_BT)) BtHost::tapeListen(false);
        return;
    }
    BtHost::Known kn;
    if (BtHost::tapeKnown(&kn, 1) == 1) btTapeUse(kn);
    else btTapePair();
}

// Audio > Driver > Bluetooth: play through the most recent added device, or add one.
void act_btAudio() {
    BtHost::Known kn;
    if (BtHost::known(false, &kn, 1) == 1) btUseKnown(false, kn);
    else btAddNew(false);
}
#endif

#if ZIFI_NET_CLIENT
// The session itself is the shared OSDMain core (alt-stack + live log page); only
// the entry is here. runModal has already handed it the palette.
void act_ftpServer() { ::ftpServerRun(); }

// One scrolling URL field replaces the classic scheme/host/path split — that split
// only existed because inlineTextEdit capped text at the field width; uiEditLine
// pans past the box. Session-remembered, like the classic fields (RAM only).
void act_httpTest() {
    static string url = "https://";
    if (!uiPrompt(TXT_NET_URL_PROMPT, url, 255)) return;
    ::netHttpTestUrl(url);
}
#endif

// ── Hardware info ──────────────────────────────────────────────────────────────
void act_chipInfo()     { OSD::ChipInfo(); }
void act_boardInfo()    { OSD::BoardInfo(); }
void act_memoryInfo()   { OSD::MemoryInfo(); }
void act_emulatorInfo() { OSD::EmulatorInfo(); }
void act_hidDevices()   { OSD::HIDDevices(); }
void act_speedTestOne(int32_t opt) { OSD::SpeedTestRun((uint8_t)opt); }

} // namespace nm

