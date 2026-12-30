// Keyboard grab: while the window has the focus the desktop's own shortcuts
// (GNOME: Alt+F1..F10, Super, Alt+Tab ...) go to the emulator instead.
//
// SDL does the grab itself (XGrabKeyboard on X11, keyboard-shortcuts-inhibit on
// Wayland, a low-level hook on Windows). One case needs help: an X11 window under
// Xwayland. mutter honours such a grab only for a window that announced itself with
// an _XWAYLAND_MAY_GRAB_KEYBOARD client message (or is listed in the gsettings key
// org.gnome.mutter.wayland xwayland-grab-access-rules), see mutter's
// meta_xwayland_grab_is_granted(). The message must be there before the grab.
//
// Kept apart from host_main.cpp: Xlib.h's macros (None, Bool, Status, Always) must
// not meet the emulator's headers.
#include <SDL.h>
#include <SDL_syswm.h>

#if defined(HOST_X11) && defined(SDL_VIDEO_DRIVER_X11)
#include <X11/Xlib.h>
static void announceXwaylandGrab(SDL_Window* win) {
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(win, &info) || info.subsystem != SDL_SYSWM_X11) return;
    Display* dpy = info.info.x11.display;
    XEvent ev{};
    ev.xclient.type = ClientMessage;
    ev.xclient.window = info.info.x11.window;
    ev.xclient.message_type = XInternAtom(dpy, "_XWAYLAND_MAY_GRAB_KEYBOARD", False);
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = 1;
    XSendEvent(dpy, DefaultRootWindow(dpy), False, SubstructureNotifyMask | SubstructureRedirectMask, &ev);
    XSync(dpy, False);
}
#else
static void announceXwaylandGrab(SDL_Window*) {}
#endif

static bool s_grab = false, s_mouse = false;
static void showTitle(SDL_Window* win) {
    SDL_SetWindowTitle(win,
        s_grab && s_mouse ? "pico-speccy  [keyboard + mouse grabbed, Ctrl+Alt+G / Ctrl+Alt+M release]" :
        s_grab            ? "pico-speccy  [keyboard grabbed, Ctrl+Alt+G releases]" :
        s_mouse           ? "pico-speccy  [mouse grabbed, Ctrl+Alt+M releases]" : "pico-speccy");
}

void host_kbdgrab_init(SDL_Window* win) { announceXwaylandGrab(win); }

bool host_kbdgrab_on() { return s_grab; }

void host_kbdgrab_set(SDL_Window* win, bool on) {
    s_grab = on;
    SDL_SetWindowKeyboardGrab(win, on ? SDL_TRUE : SDL_FALSE);
    showTitle(win);
}

// The mouse: grabbed, the pointer is hidden and held in the window and its relative
// motion is the emulated machine's mouse (host_main.cpp); released, it is the desktop's.
bool host_mousegrab_on() { return s_mouse; }

void host_mousegrab_set(SDL_Window* win, bool on) {
    if (SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE) != 0 && on) return;
    s_mouse = on;
    showTitle(win);
}

// Wine keeps its NumLock in step with the X server by sending a made-up NumLock
// press before another key (winex11 update_lock_state), and the firmware takes
// NumLock as the Max speed key. Seen 2026-12-29: a NumLock down/up nobody pressed.
#ifdef _WIN32
#include <windows.h>
bool host_under_wine() {
    static const bool wine = GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != nullptr;
    return wine;
}
// A restart (host_platform.cpp): returns when the new process shows a window, or
// after 5 s.
static BOOL CALLBACK childWindow(HWND h, LPARAM p) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != ((DWORD*)p)[0] || !IsWindowVisible(h)) return TRUE;
    ((DWORD*)p)[1] = 1;
    return FALSE;
}
extern "C" void host_wait_child_window(intptr_t process) {
    DWORD st[2] = { GetProcessId((HANDLE)process), 0 };
    for (int i = 0; i < 250 && !st[1]; i++) {
        if (WaitForSingleObject((HANDLE)process, 20) != WAIT_TIMEOUT) return;   // it died
        EnumWindows(childWindow, (LPARAM)st);
    }
    Sleep(150);   // its first (black) frame
}
#else
bool host_under_wine() { return false; }
#endif
