// pico-speccy — the joystick keyboard-mapping page of the new UI.
//
// The classic joyDialog's value is its SPATIAL layout: you see where a pad
// button physically is and what ZX key it fires, and JoyTest lights the real
// button up as you press it. That is preserved here 1:1 — same 14 cells, same
// neighbour table (each cell names its left/right/up/down neighbour, so the
// cursor walks the pad's plan, not a list), same JoyTest. What changed is the
// rendering: UiGfx primitives and the UI palette instead of zxColor()/vga.rect,
// with the menu's own header and footer around it.
//
// The key picker reuses the classic tables via OSD::joyPickKey(), so the option
// -> VirtualKey mapping lives in exactly one place.

#include "OSDNewMenu.h"


#include <string.h>
#include <stdio.h>

#include "UiJoy.h"
#include "UiGfx.h"
#include "UiFont.h"
#include "UiRender.h"       // SYM_* glyphs
#include "UiDialog.h"
#include "UiStrings.h"
#include "app/messages.h"      // OSD_DLG_SETJOYMAPDEFAULTS
#include "OSDMain.h"
#include "app/Config.h"
#include "app/ESPectrum.h"
#include "app/JoyProfiles.h"
#include "app/TryAlloc.h"
#include "fs/FileUtils.h"
#include "drivers/input/fabutils.h"
#include "drivers/input/keyboard.h"         // fabgl::joyZxKey
#include "speccy/z80/z80.h"                 // must precede z80operations.h (RegisterPair)
#include "speccy/z80/z80operations.h"       // Z80Ops::isNext
#include "speccy/machines/Next/NextPorts.h" // NextPorts::joyMode
#include "UiNav.h"                          // requestClose
#include "LEDIndicators.h"                  // LED::readActive(KEMPJOY)
#include "speccy/z80/CPU.h"                 // CPU::paused (learn mode)
#include "speccy/video/Video.h"             // VIDEO::brdChange (learn mode)
#include <pico/stdlib.h>

namespace nm {

// ── the pad's plan ─────────────────────────────────────────────────────────────
// Cell geometry is in "design pixels" of a 320x240 surface and scaled to the live
// one at draw time. Neighbours are the classic joyDialog's table (its rows 0..13
// plus the two buttons), which is what makes the cursor move like a pad and not
// like a list.
struct Cell {
    int16_t x, y;             // top-left of the value pill, design pixels
    int8_t  nl, nr, nu, nd;   // neighbour indices, -1 = edge
    const char* cap;          // caption, drawn above the pill
    int8_t  w;                // pill width in design pixels (0 = default)
};

#define J_LEFT 0
#define J_RIGHT 1
#define J_UP 2
#define J_DOWN 3
#define J_START 4
#define J_MODE 5
#define J_A 6
#define J_B 7
#define J_C 8
#define J_X 9
#define J_Y 10
#define J_Z 11
#define J_L2 12
#define J_R2 13
#define J_OK 14
#define J_TEST 15
#define J_DEF 16
#define J_TYPE 17
#define J_CELLS 18

static const Cell kCells[J_CELLS] = {
    // The caption sits ABOVE its pill (the classic put it to the right, which
    // collided once the pills grew), so a cell owns a caption row + a pill row.
    // The D-pad column is wider: its values are the longest labels ("Joy.Right",
    // "Joy.Select"), and they must not be clipped. The two button columns are
    // narrower ("Joy.A", "None") and pushed right to make room.
    //  x    y   nl      nr       nu       nd       caption   w
    {   4,  82, -1,      J_RIGHT, J_UP,    J_DOWN,  "Left",   66 },
    {  76,  82, J_LEFT,  J_X,     J_UP,    J_DOWN,  "Right",  66 },
    {  40,  52, -1,      J_A,     J_TYPE,  J_LEFT,  "Up",     66 },
    {  40, 112, -1,      J_C,     J_LEFT,  J_START, "Down",   66 },
    {   4, 142, -1,      J_MODE,  J_DOWN,  J_OK,    "Start",  66 },
    {  76, 142, J_START, J_L2,    J_RIGHT, J_DEF,   "Select", 66 },
    { 168,  52, J_UP,    J_B,     J_TYPE,  J_X,     "A",      54 },
    { 250,  52, J_A,     -1,      J_TYPE,  J_Y,     "B",      54 },
    { 168, 112, J_DOWN,  J_Z,     J_X,     J_L2,    "C",      54 },
    { 168,  82, J_RIGHT, J_Y,     J_A,     J_C,     "X",      54 },
    { 250,  82, J_X,     -1,      J_B,     J_Z,     "Y",      54 },
    { 250, 112, J_C,     -1,      J_Y,     J_R2,    "Z",      54 },
    { 168, 142, J_DOWN,  J_R2,    J_C,     J_TEST,  "L2",     54 },
    { 250, 142, J_L2,    -1,      J_Z,     J_TEST,  "R2",     54 },
    // The button row, left to right: Save, Load defaults, Test joystick (the
    // table order is by index: J_OK, J_TEST, J_DEF).
    {  16, 172, -1,      J_DEF,   J_START, -1,      nullptr,  0  },  // Save
    { 214, 172, J_DEF,   -1,      J_R2,    -1,      nullptr,  0  },  // Test joystick
    {  88, 172, J_OK,    J_TEST,  J_MODE,  -1,      nullptr,  0  },  // Load defaults
    // The joystick type is part of the profile (the same map means other things on
    // other types), so it is the FIRST field of the page, above the pad.
    {   4,  26, -1,      -1,      -1,      J_UP,    "Type",   90 },
};

// The same pad for a window narrower than 316 px or a body shorter than 184 px —
// the big HDMI modes show only the centre of the framebuffer (800x600 x3: 264x200,
// 1024x768 x4: 256x192). Same cells, same neighbours, same order; rows 22 px apart
// instead of 30, the D-pad pills 58 px instead of 66 (still 9 glyphs of value), the
// button columns pulled in. Design area 242 x 132.
static const Cell kCellsCompact[J_CELLS] = {
    //  x    y   nl      nr       nu       nd       caption   w
    {   0,  54, -1,      J_RIGHT, J_UP,    J_DOWN,  "Left",   58 },
    {  62,  54, J_LEFT,  J_X,     J_UP,    J_DOWN,  "Right",  58 },
    {  31,  32, -1,      J_A,     J_TYPE,  J_LEFT,  "Up",     58 },
    {  31,  76, -1,      J_C,     J_LEFT,  J_START, "Down",   58 },
    {   0,  98, -1,      J_MODE,  J_DOWN,  J_OK,    "Start",  58 },
    {  62,  98, J_START, J_L2,    J_RIGHT, J_DEF,   "Select", 58 },
    { 128,  32, J_UP,    J_B,     J_TYPE,  J_X,     "A",      54 },
    { 188,  32, J_A,     -1,      J_TYPE,  J_Y,     "B",      54 },
    { 128,  76, J_DOWN,  J_Z,     J_X,     J_L2,    "C",      54 },
    { 128,  54, J_RIGHT, J_Y,     J_A,     J_C,     "X",      54 },
    { 188,  54, J_X,     -1,      J_B,     J_Z,     "Y",      54 },
    { 188,  76, J_C,     -1,      J_Y,     J_R2,    "Z",      54 },
    { 128,  98, J_DOWN,  J_R2,    J_C,     J_TEST,  "L2",     54 },
    { 188,  98, J_L2,    -1,      J_Z,     J_TEST,  "R2",     54 },
    {   0, 121, -1,      J_DEF,   J_START, -1,      nullptr,  0  },  // Save
    { 140, 121, J_DEF,   -1,      J_R2,    -1,      nullptr,  0  },  // Test joystick
    {  44, 121, J_OK,    J_TEST,  J_MODE,  -1,      nullptr,  0  },  // Load defaults
    {   0,  10, -1,      -1,      -1,      J_UP,    "Type",   90 },
};
static constexpr int kCompactW = 242, kCompactH = 132;

// The table the page is laid out with this time (computeJoyLayout picks it).
static const Cell* KC = kCells;

// Display names of the JOY_* types (index = value).
static const char* const kTypeShow[] = { "Cursor", "Kempston", "Sinclair 1", "Sinclair 2", "Fuller" };
static const char* typeShow(uint8_t t) { return t < 5 ? kTypeShow[t] : "?"; }

// Pill width of a cell, in live pixels.
static inline int cellW(int i) { return (KC[i].w ? KC[i].w : 56) * Sf.glyphScale; }

// JoyTest: is the physical pad control behind cell c held right now? The D-pad,
// A/B, Start and Select arrive as VK_DPAD_* and keyboard.cpp joyMap turns them
// into VK_JOY_* ONLY for Kempston / Fuller / Custom; on Sinclair 1/2 and Cursor
// they become ZX digit keys instead, so a test that read VK_JOY_* alone lit only
// the raw extras (C X Y Z L2 R2). VK_DPAD_* state is kept on every type.
// Indexed by cell (J_LEFT..J_R2 = 0..13 = the joydef slot order).
static bool joyCellDown(fabgl::Keyboard* kbd, int c) {
    static const uint16_t dpad[8] = {
        fabgl::VK_DPAD_LEFT, fabgl::VK_DPAD_RIGHT, fabgl::VK_DPAD_UP, fabgl::VK_DPAD_DOWN,
        fabgl::VK_DPAD_START, fabgl::VK_DPAD_SELECT, fabgl::VK_DPAD_FIRE, fabgl::VK_DPAD_ALTFIRE
    };
    static const uint16_t joy[14] = {
        fabgl::VK_JOY_LEFT, fabgl::VK_JOY_RIGHT, fabgl::VK_JOY_UP, fabgl::VK_JOY_DOWN,
        fabgl::VK_JOY_START, fabgl::VK_JOY_MODE, fabgl::VK_JOY_A, fabgl::VK_JOY_B,
        fabgl::VK_JOY_C, fabgl::VK_JOY_X, fabgl::VK_JOY_Y, fabgl::VK_JOY_Z,
        fabgl::VK_JOY_L2, fabgl::VK_JOY_R2
    };
    if (c < 0 || c >= 14) return false;
    if (kbd->isVKDown((fabgl::VirtualKey)joy[c])) return true;
    return c < 8 && kbd->isVKDown((fabgl::VirtualKey)dpad[c]);
}

// ── layout ─────────────────────────────────────────────────────────────────────

struct JoyLayout {
    int ix, iy, iw, ih, margin, hdr_h, foot_h, pad;
    int ox, oy;                 // origin of the design grid inside the body
    int sx;                     // horizontal scale (DS80 doubles it)
    int pill_w, pill_h;
};
static JoyLayout JL;

static void computeJoyLayout() {
    const int sc = Sf.glyphScale;
    JL.pad = 2 * sc;
    JL.margin = 2 * sc;
    JL.ix = JL.margin + sc;
    JL.iy = 3;
    JL.iw = Sf.w - 2 * JL.ix;
    JL.ih = Sf.h - JL.iy - 3;
    JL.hdr_h = UI_FONT_H + 6;
    JL.foot_h = UI_FONT_H + 4;
    JL.sx = sc;                             // design grid is 320 px wide
    JL.pill_w = 56 * sc;
    JL.pill_h = 11;
    // Centre the 312x190 design area in the body.
    const int body_y = JL.iy + JL.hdr_h;
    const int body_h = JL.iy + JL.ih - JL.foot_h - body_y;
    // The full pad needs 316 px across and ~184 down; anything smaller (the big HDMI
    // modes' centre window) gets the compact table.
    if (Sf.w < 316 * sc || body_h < 184) {
        KC = kCellsCompact;
        JL.ox = (Sf.w - kCompactW * sc) / 2;
        if (JL.ox < JL.ix) JL.ox = JL.ix;
        JL.oy = body_y + (body_h - kCompactH) / 2;
        if (JL.oy < body_y) JL.oy = body_y;
        return;
    }
    KC = kCells;
    JL.ox = (Sf.w - 310 * sc) / 2;
    if (JL.ox < JL.ix) JL.ox = JL.ix;
    JL.oy = body_y + (body_h - 190) / 2 - 4;
    if (JL.oy < body_y) JL.oy = body_y;
}

static inline int cx(int i) { return JL.ox + KC[i].x * JL.sx; }
static inline int cy(int i) { return JL.oy + KC[i].y; }

// ── drawing ────────────────────────────────────────────────────────────────────


// The page edits a WORKING COPY of one profile: its type and its 14 targets. What
// it is a copy of is s_target: a SLOT of the profile file (the working copy's name is
// empty while that slot is still empty — a new profile), or -1 for the live map
// before it was ever given a slot.
static int  s_sel;                  // focused cell
static int  s_setupLast = -1;       // Setup mode: the control pressed last (-1 = none)
static int8_t s_holdSlot = -1;      // Setup mode learn: the control held down, -1 = none
static bool   s_ldirty;             // learn changed the live map; written when Setup mode goes off
// The pad as it was before Setup mode put the defaults on (s_stashed): back on when
// the mode goes off with nothing learned.
static bool     s_stashed;
static uint8_t  s_stType;
static uint16_t s_stMap[14];
static char     s_stProf[JoyProf::NAME_LEN];
static constexpr char kLearnBase[] = "PadSetup";
static bool isLearnProfile(const string& n) { return !strncmp(n.c_str(), kLearnBase, sizeof kLearnBase - 1); }
static void learnSaveSession();
static bool s_test;                 // JoyTest mode
static JoyProf::Profile s_work;     // working copy (name, type, map)
static JoyProf::Profile s_orig;     // what Esc compares against
static int  s_target;               // slot in the file, -1 = none chosen yet
static bool s_lit[14];              // JoyTest: control is pressed right now

static void drawCell(int i) {
    const int x = cx(i), y = cy(i);
    const bool sel = (i == s_sel);

    if (i >= J_OK && i != J_TYPE) {                   // the three buttons
        const char* txt = (i == J_OK) ? "Save" : (i == J_TEST) ? "Test joystick" : "Load defaults";
        const int w = ((int)strlen(txt) + 2) * glyphW();
        fill(x, y - 1, w, JL.pill_h, sel ? C_SEL_BG : C_PANEL_ALT);
        text(x + glyphW(), y, txt, sel ? C_WHITE : C_TEXT);
        return;
    }

    // The pad control's name goes ABOVE its pill (lit in JoyTest), the assigned
    // ZX key inside it. Both are clipped to the cell's own 56-px column, so
    // neighbours can never overlap.
    const UiColor capInk = s_test ? ((i < 14 && s_lit[i]) ? C_ACCENT : C_TEXT_DIM)
                                  : (sel ? C_WHITE : C_TEXT_DIM);
    if (KC[i].cap) {
        fill(x, y - UI_FONT_H - 2, cellW(i), UI_FONT_H + 1, C_PANEL);
        textClip(x, y - UI_FONT_H - 1, cellW(i), KC[i].cap, capInk);
    }

    string kn;
    if (i == J_TYPE) {
        kn = typeShow(s_work.type);
    } else {
        kn = OSD::vkToText(s_work.map[i]);
        while (!kn.empty() && kn.back() == ' ') kn.pop_back();
        while (!kn.empty() && kn.front() == ' ') kn.erase(0, 1);
    }

    const bool lit = s_test && i < 14 && s_lit[i];
    fill(x, y - 1, cellW(i), JL.pill_h, sel && !s_test ? C_SEL_BG : C_PANEL_ALT);
    frame(x, y - 1, cellW(i), JL.pill_h, lit ? C_ACCENT : C_SEP);
    textClip(x + 2 * Sf.glyphScale, y, cellW(i) - 4 * Sf.glyphScale, kn.c_str(),
             sel && !s_test ? C_WHITE : C_TEXT);
}

static void drawAllCells() {
    for (int i = 0; i < J_CELLS; i++) drawCell(i);
}

static void drawFooterJoy() {
    const int fy = JL.iy + JL.ih - JL.foot_h;
    fill(JL.ix, fy, JL.iw, JL.foot_h, C_FOOT_BG);
    hline(JL.ix, fy, JL.iw, C_SEP);
    text(JL.ix + JL.pad, fy + 3,
         s_test ? "Press pad buttons   Esc Leave test"
                : SYM_UP SYM_DOWN SYM_LEFT SYM_RIGHT " Move  " SYM_ENTER " Assign  Del Clear  Esc Close",
         C_TEXT_DIM);
    roundRectBorder(JL.margin, JL.iy - 1, Sf.w - 2 * JL.margin, JL.ih + 2, 4, C_SEP, C_BG);
}

static void drawChromeJoy() {
    fill(0, 0, Sf.w, Sf.h, C_BG);
    roundRect(JL.margin, JL.iy - 1, Sf.w - 2 * JL.margin, JL.ih + 2, 4, C_SEP, C_PANEL);
    fill(JL.ix, JL.iy, JL.iw, JL.hdr_h, C_PANEL);
    rainbow(JL.ix + JL.pad, JL.iy + 3);
    const int tx = JL.ix + JL.pad + rainbowW() + 2 * JL.pad;
    text(tx, JL.iy + 4, TXT_JOY_MAPPING, C_WHITE);
    // Right of the title: which profile this is (or that it has none yet).
    const char* jt = s_test ? "Test joystick"
                   : s_work.name[0] ? s_work.name : TXT_JOYPROF_UNSAVED;
    const int tw = textWidth(TXT_JOY_MAPPING);
    const int room = JL.ix + JL.iw - JL.pad - (tx + tw + 2 * glyphW());
    const int jw = textWidth(jt) < room ? textWidth(jt) : room;
    if (room > 0)
        textClip(JL.ix + JL.iw - jw - JL.pad, JL.iy + 4, jw, jt,
                 s_test ? C_ACCENT : C_TEXT_DIM);
    hline(JL.ix, JL.iy + JL.hdr_h - 1, JL.iw, C_SEP);
    drawAllCells();
    drawFooterJoy();
}

// ── profile storage ────────────────────────────────────────────────────────────
// The file is small (16 slots), so every change reads it, edits it and writes it
// back whole. The list lives on the heap only for the length of the operation.
// It always holds all JoyProf::MAX slots; an empty one has name "".

struct JoyList {
    JoyProf::Profile p[JoyProf::MAX];
    int n;                              // always JoyProf::MAX
};

static JoyList* listLoad() {
    JoyList* l = (JoyList*)tryMalloc(sizeof(JoyList));
    if (!l) return nullptr;
    Config::joyProfilesLoad(l->p, JoyProf::MAX);
    l->n = JoyProf::MAX;
    return l;
}

static bool sameMap(const JoyProf::Profile& a, const JoyProf::Profile& b) {
    return a.type == b.type && !memcmp(a.map, b.map, sizeof(a.map));
}

// Make `p` the live pad and remember its name; persisted in storage.nvs.
static void applyLive(const JoyProf::Profile& p, bool named) {
    Config::joystick = p.type;
    for (int i = 0; i < 14; i++) Config::joydef[i] = p.map[i];
    Config::joy_profile = named ? p.name : "";
    Config::save();
}

static void liveToProfile(JoyProf::Profile& p) {
    memset(&p, 0, sizeof(p));
    p.type = Config::joystick < 5 ? Config::joystick : JOY_KEMPSTON;
    for (int i = 0; i < 14; i++) p.map[i] = Config::joydef[i];
}

static void invalidateRows();     // the pick list's session cache (below)

// Save the working copy into its slot. A profile that already exists is overwritten
// in place and nothing is asked; a new one (an empty slot) asks for its name first.
// The saved profile becomes the live one — editing a map is what you do to the pad
// you are about to use.
static bool saveWork() {
    if (!FileUtils::fsMount) {            // no card: no library, the live pad only
        applyLive(s_work, false);
        s_orig = s_work;
        return true;
    }
    JoyList* l = listLoad();
    if (!l) { uiToast(TXT_JOYPROF_NOMEM, true, 1500); return false; }

    int idx = s_target;
    if (s_work.name[0]) {
        // An existing profile. If the file moved under us (edited on a PC), find it
        // again by name; gone altogether = it goes back into the slot it came from.
        if (idx < 0 || strcmp(l->p[idx].name, s_work.name)) {
            const int f = JoyProf::find(l->p, l->n, s_work.name);
            if (f >= 0) idx = f;
            else if (idx >= 0 && l->p[idx].name[0]) idx = -1;   // its slot went to another profile
        }
    }
    if (idx < 0) {                        // no slot chosen (Mapping on an unsaved pad): the first free one
        for (int i = 0; i < l->n && idx < 0; i++) if (!l->p[i].name[0]) idx = i;
        if (idx < 0) { uiToast(TXT_JOYPROF_FULL, true, 2000); free(l); return false; }
    }
    if (!s_work.name[0]) {
        string nm_;
        for (;;) {
            if (!uiPrompt(TXT_JOYPROF_NAME, nm_, JoyProf::NAME_LEN - 1)) { free(l); return false; }
            JoyProf::Profile t = s_work;
            if (!JoyProf::setName(t, nm_.c_str())) continue;
            const int dup = JoyProf::find(l->p, l->n, t.name);
            if (dup >= 0 && dup != idx) { uiToast(TXT_JOYPROF_DUP, true, 1500); continue; }
            memcpy(s_work.name, t.name, sizeof(s_work.name));
            break;
        }
    }
    l->p[idx] = s_work;
    uiBusy(TXT_MSG_SAVING_SNAP);
    const bool ok = Config::joyProfilesSave(l->p, l->n);
    free(l);
    if (!ok) { uiToast(TXT_JOYPROF_SAVE_ERR, true, 2000); return false; }
    s_target = idx;
    s_orig = s_work;
    applyLive(s_work, true);
    invalidateRows();
    return true;
}

// ── the page ───────────────────────────────────────────────────────────────────

static void mappingPage() {
    gfxBegin();
    computeJoyLayout();

    memset(s_lit, 0, sizeof(s_lit));
    // Setup mode: open on the control the user just tried in the game, so what
    // surprised them there is one Enter away.
    s_sel = (Config::joySetup && s_setupLast >= 0) ? s_setupLast : J_TYPE;
    s_test = false;

    // The pad's own VKs must not steer the cursor while we are mapping it.
    const bool savedCursorAsJoy = Config::CursorAsJoy;
    Config::CursorAsJoy = false;
    // JoyTest drives the LIVE pad; what it was is put back afterwards, so testing a
    // map that is never saved leaves the running one alone.
    uint8_t  liveType = Config::joystick;
    uint16_t liveMap[14];
    memcpy(liveMap, Config::joydef, sizeof(liveMap));

    drawChromeJoy();

    auto kbd = ESPectrum::PS2Controller.keyboard();
    { fabgl::VirtualKeyItem d; while (kbd->virtualKeyAvailable()) kbd->getNextVirtualKey(&d); }

    auto leaveTest = [&]() {
        s_test = false;
        memset(s_lit, 0, sizeof(s_lit));
        Config::joystick = liveType;
        memcpy(Config::joydef, liveMap, sizeof(liveMap));
        drawChromeJoy();
    };

    int testExit = 0;
    fabgl::VirtualKeyItem k;
    while (1) {
        // ── JoyTest: light the pressed controls, B held for ~5 ticks leaves ────
        if (s_test) {
            bool dirty = false;
            for (int c = 0; c < 14; c++) {
                const bool down = joyCellDown(kbd, c);
                if (down != s_lit[c]) { s_lit[c] = down; dirty = true; }
            }
            if (dirty) drawAllCells();
            if (joyCellDown(kbd, J_B)) {         // B held leaves (any joystick type)
                if (++testExit == 5) { leaveTest(); testExit = 0; }
            } else testExit = 0;
        }

        if (!kbd->virtualKeyAvailable()) { uiIdle(s_test ? 50 : 5); continue; }
        if (!ESPectrum::readKbd(&k) || !k.down) continue;

        if (k.vk == fabgl::VK_ESCAPE || k.vk == fabgl::VK_F1) {
            if (s_test) {                       // leave the test, stay on the page
                leaveTest();
                OSD::clickNoPause();
                continue;
            }
            if (!sameMap(s_work, s_orig) && uiConfirm("Save the joystick mapping?")) {
                if (!saveWork()) { drawChromeJoy(); continue; }   // name prompt backed out
            }
            break;
        }
        if (s_test) continue;                   // in test mode only Esc/pad matter

        int ns = s_sel;
        switch (k.vk) {
            case fabgl::VK_MENU_LEFT:  ns = KC[s_sel].nl; break;
            case fabgl::VK_MENU_RIGHT: ns = KC[s_sel].nr; break;
            case fabgl::VK_MENU_UP:    ns = KC[s_sel].nu; break;
            case fabgl::VK_MENU_DOWN:  ns = KC[s_sel].nd; break;

            case fabgl::VK_DELETE:
                if (s_sel < 14) {
                    s_work.map[s_sel] = fabgl::VK_NONE;
                    drawCell(s_sel);
                    OSD::clickNoPause();
                }
                continue;

            case fabgl::VK_MENU_ENTER:
                if (s_sel == J_OK) {            // Save
                    if (saveWork()) uiToast(TXT_JOYPROF_SAVED, false, 1000);
                    liveType = Config::joystick;
                    memcpy(liveMap, Config::joydef, sizeof(liveMap));
                    drawChromeJoy();
                    continue;
                }
                if (s_sel == J_TEST) {          // enter JoyTest with the working map
                    Config::joystick = s_work.type;
                    memcpy(Config::joydef, s_work.map, sizeof(liveMap));
                    s_test = true;
                    testExit = 0;
                    drawChromeJoy();
                    continue;
                }
                if (s_sel == J_DEF) {           // default map of the chosen type
                    // Into the working copy only: Save (or the question on Esc)
                    // is what makes it stick, so this can still be backed out.
                    Config::joyDefaults(s_work.type, s_work.map);
                    drawAllCells();
                    OSD::clickNoPause();
                    continue;
                }
                if (s_sel == J_TYPE) {          // pick the joystick type
                    const int t = uiPickList(TXT_JOY_TYPE, kTypeShow, 5, s_work.type);
                    if (t >= 0 && t != s_work.type) {
                        s_work.type = (uint8_t)t;
                        // Each type has its own default map. Declining keeps the map:
                        // the pad controls mean the same thing on every type.
                        if (uiConfirm(OSD_DLG_SETJOYMAPDEFAULTS, TXT_JOY_TYPE, /*default_yes=*/true))
                            Config::joyDefaults(s_work.type, s_work.map);
                    }
                    drawChromeJoy();
                    continue;
                }
                {                               // assign a key to this control
                    const int nv = OSD::joyPickKey(s_work.map[s_sel]);
                    if (nv >= 0) s_work.map[s_sel] = (uint16_t)nv;
                    drawChromeJoy();            // the picker drew over us
                }
                continue;

            default: continue;
        }
        if (ns >= 0 && ns != s_sel) {
            const int old = s_sel;
            s_sel = ns;
            drawCell(old);
            drawCell(s_sel);
            OSD::clickNoPause();
        }
    }

    Config::CursorAsJoy = savedCursorAsJoy;
    gfxEnd();
}

// Joystick > Mapping: the live pad, as the profile it was loaded from or saved to —
// or as a new, still unnamed one (Save then asks for the name).
void joyMappingPage() {
    liveToProfile(s_work);
    s_target = -1;
    if (!Config::joy_profile.empty() && FileUtils::fsMount) {
        JoyList* l = listLoad();
        if (l) {
            const int i = JoyProf::find(l->p, l->n, Config::joy_profile.c_str());
            if (i >= 0) {
                s_target = i;
                memcpy(s_work.name, l->p[i].name, sizeof(s_work.name));
            }
            free(l);
        }
    }
    s_orig = s_work;
    mappingPage();
}

// ── Joystick > Profile: the pick list ─────────────────────────────────────────
// The Config-profiles shape: all JoyProf::MAX numbered slots are always listed,
// "#NN name" or a bare "#NN" for an empty one, value = the slot index. The table is
// cached for the menu session (the renderer asks for it per drawn row) and allocated
// only while the menu is up.

#define JP_LBL  (JoyProf::NAME_LEN + 4)
struct JoyRows {
    JoyList list;
    Option  opts[JoyProf::MAX];
    char    lbl[JoyProf::MAX][JP_LBL];
    bool    valid;
};
static JoyRows* s_rows = nullptr;

static void invalidateRows() { if (s_rows) s_rows->valid = false; }

void joyProfilesSessionBegin() { invalidateRows(); }
void joyProfilesSessionEnd()   { free(s_rows); s_rows = nullptr; }

static JoyRows* jpRows() {
    if (!s_rows) {
        s_rows = (JoyRows*)tryMalloc(sizeof(JoyRows));
        if (!s_rows) return nullptr;
        s_rows->valid = false;
    }
    if (!s_rows->valid) {
        JoyList& l = s_rows->list;
        Config::joyProfilesLoad(l.p, JoyProf::MAX);
        l.n = JoyProf::MAX;
        for (int i = 0; i < l.n; i++) {
            if (l.p[i].name[0]) snprintf(s_rows->lbl[i], JP_LBL, "#%02d %s", i + 1, l.p[i].name);
            else                snprintf(s_rows->lbl[i], JP_LBL, "#%02d", i + 1);
            s_rows->opts[i] = { s_rows->lbl[i], (int32_t)i, nullptr };
        }
        s_rows->valid = true;
    }
    return s_rows;
}

const Option* joyprof_rows(uint8_t& cnt) {
    JoyRows* r = jpRows();
    if (!r) { cnt = 0; return nullptr; }
    cnt = (uint8_t)r->list.n;
    return r->opts;
}

// Which row is the live pad: its profile's slot, -1 when it has none.
int32_t joyprof_current() {
    if (Config::joy_profile.empty()) return -1;
    JoyRows* r = jpRows();
    if (!r) return -1;
    return JoyProf::find(r->list.p, r->list.n, Config::joy_profile.c_str());
}

// The collapsed row's value: the live profile's name, with a '*' while the live pad
// no longer matches it (a type cycled with the hot key, a test left mid-edit).
static char s_vlabel[24];
const char* joyprof_vlabel() {
    const int32_t i = joyprof_current();
    if (i < 0) return TXT_JOYPROF_UNSAVED;
    JoyProf::Profile live;
    liveToProfile(live);
    const JoyProf::Profile& p = s_rows->list.p[i];
    snprintf(s_vlabel, sizeof(s_vlabel), "%.13s%s", p.name, sameMap(live, p) ? "" : "*");
    return s_vlabel;
}

// Enter = use it, F4 = edit, F6 = rename, F8 = remove. On an EMPTY slot Enter (and
// F4) add a profile there.
void joyprof_key(int32_t tag, uint8_t key) {
    JoyRows* r = jpRows();
    if (!r) { uiToast(TXT_JOYPROF_NOMEM, true, 1500); return; }
    if (tag < 0 || tag >= r->list.n) return;

    if (!r->list.p[tag].name[0]) {
        if (key != 0 && key != 3 && key != 4) return;
        // A new profile always starts from the defaults (Kempston + its default
        // map), never from the live pad. Save asks for its name.
        memset(&s_work, 0, sizeof(s_work));
        s_work.type = JOY_KEMPSTON;
        Config::joyDefaults(s_work.type, s_work.map);
        s_target = tag;
        s_orig = s_work;
        mappingPage();
        invalidateRows();
        return;
    }
    JoyProf::Profile p = r->list.p[tag];

    if (key == 0 || key == 3) {                       // use
        applyLive(p, true);
        char msg[48];
        snprintf(msg, sizeof(msg), " Joystick: %s ", p.name);
        uiToast(msg, false, 900);
        return;
    }
    if (key == 4) {                                   // edit
        s_work = p;
        s_target = tag;
        s_orig = p;
        mappingPage();
        invalidateRows();
        return;
    }
    if (key == 6) {                                   // rename
        string nn = p.name;
        for (;;) {
            if (!uiPrompt(TXT_JOYPROF_NAME, nn, JoyProf::NAME_LEN - 1)) return;
            JoyProf::Profile t = p;
            if (!JoyProf::setName(t, nn.c_str())) continue;
            if (!strcmp(t.name, p.name)) return;
            if (JoyProf::find(r->list.p, r->list.n, t.name) >= 0) {
                uiToast(TXT_JOYPROF_DUP, true, 1500);
                continue;
            }
            const bool wasLive = (Config::joy_profile == p.name);
            r->list.p[tag] = t;
            if (!Config::joyProfilesSave(r->list.p, r->list.n)) {
                uiToast(TXT_JOYPROF_SAVE_ERR, true, 2000);
            } else if (wasLive) {
                Config::joy_profile = t.name;
                Config::save();
            }
            invalidateRows();
            return;
        }
    }
    if (key == 8) {                                   // remove
        char q[64];
        snprintf(q, sizeof(q), "Remove profile \"%.20s\" ?", p.name);
        if (!uiConfirm(q)) return;
        memset(&r->list.p[tag], 0, sizeof(r->list.p[tag]));     // the slot empties, the others keep their numbers
        if (!Config::joyProfilesSave(r->list.p, r->list.n)) uiToast(TXT_JOYPROF_SAVE_ERR, true, 2000);
        // The live pad keeps its map; it just has no profile behind it any more.
        if (Config::joy_profile == p.name) { Config::joy_profile.clear(); Config::save(); }
        invalidateRows();
        return;
    }
}

// ── Joystick > Setup mode ──────────────────────────────────────────────────────
// The menu turns it on and closes; back in the game every pad press puts
// "<control> > <what it does>" in the top border while the game reacts to the
// same press, so the user sees which pad button is which and what the game makes
// of it. It describes what the port code actually does (ESPectrum.cpp Kempston /
// Fuller loops, keyboard.cpp joyMap), using the same helpers.

static string vkTrim(uint16_t vk) {
    string s = OSD::vkToText(vk);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(0, 1);
    return s;
}

// On: a session starts from the DEFAULT map of the joystick type (owner 2026-11-30:
// "at the first press the configuration must be the initial one"), not from whatever
// the live pad had collected; the live pad is stashed. A live PadSetup* profile is
// the exception: setting it up again goes on from it.
// Off: what was learned goes into a profile, one write (learnSaveSession); with
// nothing learned the stashed pad comes back and nothing is written.
void joySetupToggle() {
    Config::joySetup = !Config::joySetup;
    s_holdSlot = -1;                    // a hold from before must not start learning
    if (Config::joySetup) {
        s_ldirty   = false;
        s_stashed  = !isLearnProfile(Config::joy_profile);
        if (s_stashed) {
            s_stType = Config::joystick;
            memcpy(s_stMap, Config::joydef, sizeof s_stMap);
            snprintf(s_stProf, sizeof s_stProf, "%s", Config::joy_profile.c_str());
            Config::joyDefaults(Config::joystick, Config::joydef);
            Config::joy_profile.clear();
        }
        Debug::log("[JOYL] Setup mode on: %s (type=%u, was '%s')",
                   s_stashed ? "default map" : "continues", (unsigned)Config::joystick,
                   s_stashed ? s_stProf : Config::joy_profile.c_str());
        requestClose();
        OSD::notify(s_stashed ? "Joystick setup: default map" : "Joystick setup: press pad buttons",
                    LEVEL_INFO, 2500);
        return;
    }
    if (s_ldirty) {
        // What learn mode changed stayed in memory until now: one write, here, under
        // the name asked first.
        s_ldirty = false;
        learnSaveSession();
    } else if (s_stashed) {
        // Nothing learned: the pad as it was. Not written — nothing of the session
        // was (a Config::save from elsewhere meanwhile wrote the defaults; the next
        // save puts this back).
        Config::joystick = s_stType;
        memcpy(Config::joydef, s_stMap, sizeof s_stMap);
        Config::joy_profile = s_stProf;
        Debug::log("[JOYL] Setup mode off: nothing learned, pad restored ('%s')", s_stProf);
    }
    s_stashed = false;
}

const char* joySetupLabel() { return Config::joySetup ? "On" : "Off"; }

// "<pfx><control> > <what it does>" into out; returns LEVEL_INFO, or LEVEL_WARN when
// the press reaches nothing. live = the game is running (the "game not reading" check
// reads a 12-frame LED decay, meaningless while learn mode holds the game paused).
static uint8_t describe(int slot, const char* pfx, bool live, char (&out)[64]) {
    static const char* const kBit[8] = { "Right", "Left", "Down", "Up", "Fire", "Fire 2", "Select", "Start" };
    const char* cap = kCells[slot].cap;
    const uint16_t target = Config::joydef[slot];
    const uint8_t jt = Config::joyLive();
    uint8_t level = LEVEL_INFO;

    if (Config::joyKeyTarget(slot)) {
        snprintf(out, sizeof out, "%s%s > key %s", pfx, cap, vkTrim(target).c_str());
    } else if (jt == JOY_KEMPSTON) {
        // Directions always drive their own bit; the other controls resolve through
        // their joydef target (ESPectrum.cpp, the extraRaw loop).
        static const int8_t dirBit[4] = { 1, 0, 3, 2 };   // left, right, up, down
        const int bit = slot < 4 ? dirBit[slot] : Config::kempstonBit(target);
        const uint8_t port = Config::kempPortLive();
        if (bit < 0) {
            snprintf(out, sizeof out, "%s%s > %s: no Kempston bit", pfx, cap,
                     target == fabgl::VK_NONE ? "None" : vkTrim(target).c_str());
            level = LEVEL_WARN;
        } else if (Z80Ops::isNext && bit >= 6 && NextPorts::joyMode(0) < 5) {
            // The Next's plain Kempston modes (NR 05 = 001/100) never show bits 6-7:
            // only the MD modes do (zxnext.vhd, NextPorts.cpp joyRead).
            snprintf(out, sizeof out, "%s%s > %s, #%02X MD mode only", pfx, cap, kBit[bit], port);
            level = LEVEL_WARN;
        } else if (live && !LED::readActive(LED::KEMPJOY)) {
            // The Kempston read paths touch this LED (Ports.cpp, NextPorts.cpp
            // joyRead); it decays in 12 frames, so a game that polls the stick
            // keeps it lit. Dark = nothing read the port lately.
            // The action first, always: "#1F bit 2: game not reading" did not say it
            // was Down (owner 2026-11-30, a learned X in a game not polling #1F yet).
            snprintf(out, sizeof out, "%s%s > %s, game not reading #%02X", pfx, cap, kBit[bit], port);
            level = LEVEL_WARN;
        } else {
            snprintf(out, sizeof out, "%s%s > %s (#%02X bit %d)", pfx, cap, kBit[bit], port, bit);
        }
    } else if (jt == JOY_FULLER) {
        // Fuller reads the 4 directions and Joy.A only (ESPectrum.cpp).
        static const char* const kFul[7] = { "Left", "Right", "Up", "Down", nullptr, nullptr, "Fire" };
        const char* f = slot < 7 ? kFul[slot] : nullptr;
        if (f) snprintf(out, sizeof out, "%s%s > Fuller %s", pfx, cap, f);
        else { snprintf(out, sizeof out, "%s%s > no Fuller action", pfx, cap); level = LEVEL_WARN; }
    } else if (jt == JOY_SINCLAIR1 || jt == JOY_SINCLAIR2 || jt == JOY_CURSOR) {
        const fabgl::VirtualKey zx = fabgl::joyZxKey(slot, jt);
        if (zx == fabgl::VK_NONE) {
            snprintf(out, sizeof out, "%s%s > no %s action", pfx, cap, typeShow(jt));
            level = LEVEL_WARN;
        } else {
            snprintf(out, sizeof out, "%s%s > %s key %s", pfx, cap, typeShow(jt), vkTrim(zx).c_str());
        }
    } else {
        snprintf(out, sizeof out, "%s%s > joystick off", pfx, cap);
        level = LEVEL_WARN;
    }
    return level;
}

void joySetupShow(int slot, uint8_t src) {
    if (slot < 0 || slot >= 14) return;
    s_setupLast = slot;                 // the Mapping page opens on it
    if (!OSD::notifyAvailable()) return;
    // JoySrc (ESPectrum.h) -> the banner's prefix: which pad this was.
    static const char* const kSrc[] = { "", "NES ", "USB ", "DS4 ", "DS5 ", "XInput ", "F710 ", "BT ", "Pad " };
    const char* pfx = src < sizeof(kSrc) / sizeof(kSrc[0]) ? kSrc[src] : "";
    char out[64];
    const uint8_t level = describe(slot, pfx, true, out);
    OSD::notify(out, level, 3000);      // 3 s (owner 2026-11-30; was 1.5 s)
}

// ── Setup mode: learn a control in the game ────────────────────────────────────
// Hold a pad control for a second: the game pauses and the banner asks for the
// control's new job. A keyboard key = that key; another pad control = that
// control's job; the same control again = the next joystick action (cycle, kept
// after 2 s of quiet); Esc = no change. The pad and the keyboard do not reach the
// game while learning, and the game resumes only once the deciding key is released
// (or it would see it held). The live map changes (storage.nvs, like Menu+J); the
// profile shows `name*` until Mapping > Save.
enum : uint8_t { L_IDLE, L_LEARN, L_DONE };
static uint8_t  s_lstate   = L_IDLE;
static int8_t   s_lslot;                // the control being learned
static bool     s_lcycled;              // LEARN: cycling, the idle timeout keeps it
static bool     s_lheld;                // LEARN: the learned control is down (its repeats are not presses)
static bool     s_lpaused;              // CPU::paused on entry (put back on exit)
static uint16_t s_lorig;                // its target on entry
static uint16_t s_lwait;                // DONE: the key whose release resumes the game

static uint64_t s_lt;                   // IDLE: hold start; LEARN: last action; DONE: entry

static constexpr uint64_t HOLD_US      = 1000000;   // hold to learn
static constexpr uint64_t LEARN_IDLE_US = 10000000; // nothing pressed: give up
static constexpr uint64_t CYCLE_IDLE_US = 2000000;  // quiet after cycling: keep it
static constexpr uint64_t DONE_MAX_US   = 3000000;  // a release that never comes

// Every banner of a learn round is centred in one width. The game is paused, and a
// paused frame repaints no border: a shorter banner over a longer one would leave
// the old one's ends on screen ("Learn X  Set X > key M  button").
static constexpr int LEARN_W = 36;     // also what the smallest big-mode window holds

static void learnNotify(const char* msg, uint8_t level, uint16_t ms) {
    constexpr int W = LEARN_W;
    char out[64];
    const int n = (int)strlen(msg);
    const int l = n < W ? (W - n) / 2 : 0;
    snprintf(out, sizeof out, "%*s%s%*s", l, "", msg, n < W ? W - n - l : 0, "");
    OSD::notify(out, level, ms);
}

static void learnBanner(const char* fmt) {
    char out[64];
    snprintf(out, sizeof out, fmt, kCells[s_lslot].cap);
    learnNotify(out, LEVEL_INFO, 15000);
}

// Retarget the control. A key target it pressed (state only, joyMap) is let go
// first: the control's release would otherwise lift the NEW target and leave the
// old key held forever.
static void learnSet(uint16_t t) {
    const uint16_t old = Config::joydef[s_lslot];
    if (old == t) return;
    auto kbd = ESPectrum::PS2Controller.keyboard();
    if (Config::joyKeyTarget(s_lslot) && kbd->isVKDown((fabgl::VirtualKey)old))
        kbd->injectVirtualKey((fabgl::VirtualKey)old, false);
    Config::joydef[s_lslot] = t;
}

// A learned change goes into a PROFILE, so it can be seen (Joystick > Profile, the
// Mapping page) and kept apart from the profile it started from (owner 2026-11-30).
// Setup mode off: what was learned goes into a profile, under a name asked BEFORE
// anything is written (owner 2026-11-30). Offered: the live profile's name when the
// session went on from a PadSetup* one, else the first free PadSetup / PadSetup2...
// The live profile's own name updates it in place; a name another profile has is
// refused and asked again (Mapping > Save does the same); Esc drops the session's
// changes. Returns false when nothing was saved to a profile.
enum LearnSave : uint8_t { LS_OK, LS_DUP, LS_FULL, LS_ERR };

static LearnSave learnSaveAs(JoyList* l, const char* name) {
    JoyProf::Profile p;
    liveToProfile(p);
    if (!JoyProf::setName(p, name)) return LS_DUP;
    int idx = JoyProf::find(l->p, l->n, p.name);
    const bool update = idx >= 0;
    if (update && Config::joy_profile != p.name) return LS_DUP;
    for (int i = 0; i < l->n && idx < 0; i++) if (!l->p[i].name[0]) idx = i;
    if (idx < 0) return LS_FULL;
    l->p[idx] = p;
    uiBusy(TXT_MSG_SAVING_SNAP);
    const uint64_t t0 = time_us_64();
    const bool ok = Config::joyProfilesSave(l->p, l->n);
    if (ok) applyLive(p, true);         // joy_profile = its name, storage.nvs saved
    Debug::log("[JOYL] profile '%s' %s slot #%02d save=%d in %u ms", p.name,
               update ? "update" : "new", idx + 1, (int)ok, (unsigned)((time_us_64() - t0) / 1000));
    if (!ok) return LS_ERR;
    invalidateRows();
    return LS_OK;
}

static void learnSaveSession() {
    if (!FileUtils::fsMount) {          // no card: no library, the live pad only
        Config::save();
        Debug::log("[JOYL] Setup mode off: no card, live pad saved");
        uiToast(" Saved, no profile (no card) ", true, 1500);
        return;
    }
    JoyList* l = listLoad();
    if (!l) { uiToast(TXT_JOYPROF_NOMEM, true, 1500); Config::save(); return; }
    string nm_;
    if (isLearnProfile(Config::joy_profile) && JoyProf::find(l->p, l->n, Config::joy_profile.c_str()) >= 0) {
        nm_ = Config::joy_profile;
    } else {
        for (int n = 1; n <= JoyProf::MAX && nm_.empty(); n++) {
            char cand[JoyProf::NAME_LEN];
            if (n == 1) snprintf(cand, sizeof cand, "%s", kLearnBase);
            else        snprintf(cand, sizeof cand, "%s%d", kLearnBase, n);
            if (JoyProf::find(l->p, l->n, cand) < 0) nm_ = cand;
        }
    }
    for (;;) {
        if (!uiPrompt(TXT_JOYPROF_NAME, nm_, JoyProf::NAME_LEN - 1)) {
            // Esc: the session's changes are dropped, the pad as it was before.
            if (s_stashed) {
                Config::joystick = s_stType;
                memcpy(Config::joydef, s_stMap, sizeof s_stMap);
                Config::joy_profile = s_stProf;
            } else {
                // Went on from a live PadSetup*: back to what the file holds.
                const int i = JoyProf::find(l->p, l->n, Config::joy_profile.c_str());
                if (i >= 0) { Config::joystick = l->p[i].type; memcpy(Config::joydef, l->p[i].map, sizeof s_stMap); }
            }
            Debug::log("[JOYL] Setup mode off: name refused, changes dropped");
            uiToast(" Joystick changes dropped ", true, 1500);
            break;
        }
        const LearnSave r = learnSaveAs(l, nm_.c_str());
        if (r == LS_DUP)  { uiToast(TXT_JOYPROF_DUP, true, 1500); continue; }
        if (r == LS_FULL) { uiToast(TXT_JOYPROF_FULL, true, 2000); Config::save(); break; }
        if (r == LS_ERR)  { uiToast(TXT_JOYPROF_SAVE_ERR, true, 2000); break; }
        string msg = string(" Saved to profile ") + Config::joy_profile + " ";
        uiToast(msg.c_str(), false, 1500);
        break;
    }
    free(l);
}

// The change stays in memory (the live map, s_ldirty): the card is written once,
// when Setup mode goes off (joySetupToggle). Saving here took the banner 1-2 s late
// on the board (owner, DS4, 2026-11-30: "Down shows up 1-2 s later").
static void learnFinish(uint16_t waitVk) {
    s_lstate = L_DONE;
    s_lwait  = waitVk;
    s_lt     = time_us_64();
    char out[64];
    uint8_t level = LEVEL_INFO;
    if (Config::joydef[s_lslot] == s_lorig) {
        snprintf(out, sizeof out, "%s unchanged", kCells[s_lslot].cap);
        Debug::log("[JOYL] slot %d (%s) unchanged (%u)", s_lslot, kCells[s_lslot].cap, (unsigned)s_lorig);
    } else {
        s_ldirty = true;
        level = describe(s_lslot, "", false, out);
        // A new mapping is green (owner 2026-11-30); a warning stays yellow.
        if (level == LEVEL_INFO) level = LEVEL_OK;
        Debug::log("[JOYL] set slot %d (%s): %u -> %u = %s (in memory)", s_lslot, kCells[s_lslot].cap,
                   (unsigned)s_lorig, (unsigned)Config::joydef[s_lslot], out);
    }
    learnNotify(out, level, 3000);
}

bool joyLearnFeed(const fabgl::VirtualKeyItem& k) {
    const int slot = fabgl::joyPadSlot(k.vk);
    // A pad control's event carries its pad (JoySrc, stamped by injectVirtualKey).
    // One without is a KEYBOARD twin: WASD queues VK_DPAD_FIRE before a real L,
    // Cursor-as-joystick the arrows; the software typematic repeats carry none either.
    // Such a twin neither starts a hold nor counts as a pad control in learn mode
    // (learning "key L" copied Fire instead, hw 2026-11-30): the raw key follows it.
    const bool fromPad = slot >= 0 && k.scancode[1] != 0;
    // Every event in learn / done; in idle only pad edges (not the typematic repeats
    // of a held control, 30 a second).
    const bool repeat = slot >= 0 && k.down && (!fromPad || (s_lstate == L_LEARN && slot == s_lslot && s_lheld));
    if (!repeat && (s_lstate != L_IDLE || (slot >= 0 && (!k.down || slot != s_holdSlot))))
        Debug::log("[JOYL] ev st=%u vk=%u %s slot=%d src=%u hold=%d lheld=%d",
                   (unsigned)s_lstate, (unsigned)k.vk, k.down ? "dn" : "up", slot,
                   (unsigned)k.scancode[1], s_holdSlot, (int)s_lheld);
    switch (s_lstate) {
    case L_IDLE:
        if (slot >= 0) {
            // A held control auto-repeats its press (repeat_me_for_input): only a
            // NEW control restarts the hold.
            if (k.down) { if (fromPad && slot != s_holdSlot) { s_holdSlot = (int8_t)slot; s_lt = time_us_64(); } }
            else if (slot == s_holdSlot) s_holdSlot = -1;
        }
        return false;
    case L_LEARN:
        if (!k.down) {                          // releases (the held control's too)
            if (slot == s_lslot) s_lheld = false;
            return true;
        }
        if (slot >= 0 && !fromPad) return true;        // a keyboard twin / a repeat
        if (slot == s_lslot && s_lheld) return true;   // its auto-repeat
        if (k.vk == fabgl::VK_ESCAPE) {
            learnSet(s_lorig);
            learnFinish(k.vk);
        } else if (slot == s_lslot) {
            // The next joystick action. Kempston has eight; the others four + fire.
            static const uint16_t kKemp[] = {
                fabgl::VK_DPAD_FIRE, fabgl::VK_DPAD_ALTFIRE, fabgl::VK_DPAD_SELECT,
                fabgl::VK_DPAD_START, fabgl::VK_DPAD_UP, fabgl::VK_DPAD_DOWN,
                fabgl::VK_DPAD_LEFT, fabgl::VK_DPAD_RIGHT, fabgl::VK_NONE };
            static const uint16_t kOther[] = {
                fabgl::VK_DPAD_FIRE, fabgl::VK_DPAD_UP, fabgl::VK_DPAD_DOWN,
                fabgl::VK_DPAD_LEFT, fabgl::VK_DPAD_RIGHT, fabgl::VK_NONE };
            const bool kemp = Config::joyLive() == JOY_KEMPSTON;
            const uint16_t* l = kemp ? kKemp : kOther;
            const int n = kemp ? (int)(sizeof kKemp / sizeof kKemp[0]) : (int)(sizeof kOther / sizeof kOther[0]);
            int i = 0;
            while (i < n && l[i] != Config::joydef[s_lslot]) i++;
            learnSet(l[i >= n ? 0 : (i + 1) % n]);
            Debug::log("[JOYL] cycle slot %d -> %u", s_lslot, (unsigned)Config::joydef[s_lslot]);
            s_lheld = true;
            s_lcycled = true;
            s_lt = time_us_64();
            // "X = next" says the next press goes on cycling: it is still learn
            // mode, not the game (a press "to test it" moved on, to None at the end).
            char out[64];
            const uint8_t level = describe(s_lslot, "", false, out);
            const size_t len = strlen(out);
            if ((int)(len + strlen(kCells[s_lslot].cap)) + 8 <= LEARN_W)
                snprintf(out + len, sizeof out - len, " (%s=next)", kCells[s_lslot].cap);
            learnNotify(out, level, 15000);
        } else if (slot >= 0) {
            // Another control's job. A direction's job is itself (the Kempston and
            // Fuller loops drive its own bit whatever joydef says).
            static const uint16_t kDir[4] = { fabgl::VK_DPAD_LEFT, fabgl::VK_DPAD_RIGHT,
                                              fabgl::VK_DPAD_UP, fabgl::VK_DPAD_DOWN };
            const uint16_t t = slot < 4 && !Config::joyKeyTarget(slot) ? kDir[slot] : Config::joydef[slot];
            if (t == fabgl::VK_NONE) {
                // A control with no job (C X Y Z L2 R2 by default): copying it made
                // the learned one "None: no Kempston bit" (owner 2026-11-30). Ask again.
                Debug::log("[JOYL] copy slot %d <- slot %d: it has no job, ignored", s_lslot, slot);
                char msg[48];
                snprintf(msg, sizeof msg, "%s does nothing: press another", kCells[slot].cap);
                learnNotify(msg, LEVEL_WARN, 15000);
                s_lt = time_us_64();
                return true;
            }
            learnSet(t);
            Debug::log("[JOYL] copy slot %d <- slot %d (%u)", s_lslot, slot, (unsigned)t);
            learnFinish(k.vk);
        } else if (k.vk != fabgl::VK_NONE && k.vk < fabgl::VK_JOY_RIGHT) {
            // A keyboard key (the VK_JOY_* codes joyMap emits stay out). A pad control
            // mapped to a key also queues that key, but after its own DPAD event, which
            // already decided above.
            learnSet(k.vk);
            learnFinish(k.vk);
        }
        return true;
    default:                                    // L_DONE: swallow until the release
        if (!k.down && k.vk == s_lwait) {
            s_lwait = fabgl::VK_NONE;
            Debug::log("[JOYL] released vk=%u: resume", (unsigned)k.vk);
        }
        return true;
    }
}

void joyLearnTick() {
    const uint64_t now = time_us_64();
    switch (s_lstate) {
    case L_IDLE:
        if (s_holdSlot < 0 || now - s_lt < HOLD_US || !OSD::notifyAvailable()) return;
        s_lslot     = s_holdSlot;
        s_holdSlot  = -1;
        s_setupLast = s_lslot;
        s_lorig     = Config::joydef[s_lslot];
        s_lcycled   = false;
        s_lheld     = true;                 // entered while it is held
        s_lpaused   = CPU::paused;
        CPU::paused = true;
        s_lstate    = L_LEARN;
        s_lt        = now;
        Debug::log("[JOYL] learn slot %d (%s) target=%u type=%u profile='%s' paused=%d",
                   s_lslot, kCells[s_lslot].cap, (unsigned)s_lorig, (unsigned)Config::joyLive(),
                   Config::joy_profile.c_str(), (int)s_lpaused);
        learnBanner("Learn %s: press a key or button");
        return;
    case L_LEARN:
        if (now - s_lt < (s_lcycled ? CYCLE_IDLE_US : LEARN_IDLE_US)) return;
        Debug::log("[JOYL] timeout (%s)", s_lcycled ? "cycle kept" : "nothing pressed");
        learnFinish(fabgl::VK_NONE);
        return;
    default:
        if (s_lwait != fabgl::VK_NONE && now - s_lt < DONE_MAX_US) return;
        Debug::log("[JOYL] game resumes%s", s_lwait != fabgl::VK_NONE ? " (no release in 3 s)" : "");
        CPU::paused = s_lpaused;
        s_lstate    = L_IDLE;
        // The paused frames dropped the border repaints the banners asked for.
        VIDEO::brdChange    = true;
        VIDEO::brdnextframe = true;
        return;
    }
}


} // namespace nm
