// The Help pages on the PC build: the PC's own CPU, memory, video, audio and input
// devices in place of the board's chip, flash, PSRAM and pins. Called from OSDMain.cpp
// under HOST_BUILD: Alt+F1 (Hardware Info), PC info, PC devices, Memory info, HID
// devices and the Speed test's CPU row. The live pages are rebuilt once a second, so
// the constant rows are read once.
#include <SDL.h>
#include <cstdio>
#include <cstring>
#include <string>

#ifdef _WIN32
#define PSAPI_VERSION 2     // GetProcessMemoryInfo from kernel32, no psapi.lib
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

extern "C" unsigned host_display_hz(void);      // host_main.cpp
const std::string& host_root_dir();             // host_fatfs.cpp
int host_audio_hz(void);                        // host_audio.cpp: the device's own rate, 0 = none
const char* host_pad_name(int n);               // host_pad.cpp: "" = no pad
bool host_kbdgrab_on();                         // host_kbdgrab.cpp
bool host_mousegrab_on();

// The value column of the page at its narrowest (640 pixels wide): longer text is clipped.
static constexpr size_t VALUE_W = 27;

#ifndef _WIN32
// The first line of `path` that starts with `key`: what follows the key, trimmed.
static bool fileKey(const char* path, const char* key, char* out, size_t n) {
    FILE* f = fopen(path, "r");
    if (!f) return false;
    char line[256];
    const size_t kl = strlen(key);
    bool ok = false;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, key, kl) != 0) continue;
        const char* p = line + kl;
        while (*p == ' ' || *p == '\t' || *p == ':' || *p == '=' || *p == '"') p++;
        size_t l = strlen(p);
        while (l && (p[l - 1] == '\n' || p[l - 1] == '"' || p[l - 1] == ' ')) l--;
        if (l >= n) l = n - 1;
        memcpy(out, p, l);
        out[l] = 0;
        ok = true;
        break;
    }
    fclose(f);
    return ok;
}
static bool fileLine(const char* path, char* out, size_t n) {
    FILE* f = fopen(path, "r");
    if (!f) return false;
    const bool ok = fgets(out, (int)n, f) != nullptr;
    fclose(f);
    if (ok) out[strcspn(out, "\n")] = 0;
    return ok;
}
#else
static bool regStr(const char* key, const char* name, char* out, DWORD n) {
    return RegGetValueA(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, out, &n) == ERROR_SUCCESS;
}
#endif

// "AMD Ryzen 7 5800H with Radeon Graphics" / "Intel(R) Core(TM) i7-8550U CPU @ 1.80GHz"
// -> what fits the page's value column.
static void tidyCpu(char* s) {
    static const char* const cut[] = { " with ", " @ ", " w/ " };
    for (const char* c : cut) if (char* p = strstr(s, c)) *p = 0;
    static const char* const drop[] = { "(R)", "(TM)", "(tm)", " CPU", " Processor" };
    for (const char* d : drop)
        while (char* p = strstr(s, d)) memmove(p, p + strlen(d), strlen(p + strlen(d)) + 1);
    // "16-Core" and the like say what the cores row says.
    if (char* p = strstr(s, "-Core")) {
        char* b = p;
        while (b > s && b[-1] != ' ') b--;
        if (b > s) b--;
        memmove(b, p + 5, strlen(p + 5) + 1);
    }
    size_t l = strlen(s);
    while (l && s[l - 1] == ' ') s[--l] = 0;
    if (l > VALUE_W) s[VALUE_W] = 0;
}

static void osName(char* out, size_t n) {
#ifdef _WIN32
    char build[16] = "";
    regStr("SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "CurrentBuildNumber", build, sizeof build);
    const int b = atoi(build);
    // ProductName still says "Windows 10" on 11; the build number tells them apart.
    if (b >= 22000) snprintf(out, n, "Windows 11 (build %d)", b);
    else if (b >= 10240) snprintf(out, n, "Windows 10 (build %d)", b);
    else if (!regStr("SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", "ProductName", out, (DWORD)n))
        snprintf(out, n, "Windows");
#else
    if (!fileKey("/etc/os-release", "PRETTY_NAME", out, n)) snprintf(out, n, "Linux");
#endif
    if (strlen(out) > VALUE_W) out[VALUE_W] = 0;
}

void host_cpu_name(char* out, unsigned n) {
#ifdef _WIN32
    if (!regStr("HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "ProcessorNameString", out, (DWORD)n))
        snprintf(out, n, "x86_64");
#else
    if (!fileKey("/proc/cpuinfo", "model name", out, n)) snprintf(out, n, "x86_64");
#endif
    tidyCpu(out);
}

// The clock now, MHz (Linux: core 0's current frequency; Windows: the nominal one).
int host_cpu_mhz(void) {
#ifdef _WIN32
    DWORD mhz = 0, n = sizeof mhz;
    RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "~MHz",
                 RRF_RT_REG_DWORD, nullptr, &mhz, &n);
    return (int)mhz;
#else
    char v[32];
    if (fileLine("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", v, sizeof v)) return atoi(v) / 1000;
    if (fileKey("/proc/cpuinfo", "cpu MHz", v, sizeof v)) return atoi(v);
    return 0;
#endif
}

// CPU temperature x10, or INT32_MIN where the system does not give one away
// (Windows has no unprivileged source).
static int cpuTempX10() {
#ifndef _WIN32
    static char path[80];
    static bool looked = false;
    if (!looked) {
        looked = true;
        for (int i = 0; i < 16 && !path[0]; i++) {
            char p[80], name[32];
            snprintf(p, sizeof p, "/sys/class/hwmon/hwmon%d/name", i);
            if (!fileLine(p, name, sizeof name)) continue;
            if (!strcmp(name, "k10temp") || !strcmp(name, "coretemp") || !strcmp(name, "zenpower") ||
                !strcmp(name, "cpu_thermal"))
                snprintf(path, sizeof path, "/sys/class/hwmon/hwmon%d/temp1_input", i);
        }
        if (!path[0]) snprintf(path, sizeof path, "/sys/class/thermal/thermal_zone0/temp");
    }
    char v[32];
    if (fileLine(path, v, sizeof v) && atoi(v) > 0) return atoi(v) / 100;
#endif
    return INT32_MIN;
}

// Total and available memory of the PC and what this process holds, MB.
static void memMb(unsigned& total, unsigned& avail, unsigned& self) {
    total = (unsigned)SDL_GetSystemRAM();
    avail = self = 0;
#ifdef _WIN32
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) {
        total = (unsigned)(ms.ullTotalPhys >> 20);
        avail = (unsigned)(ms.ullAvailPhys >> 20);
    }
    PROCESS_MEMORY_COUNTERS pc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pc, sizeof pc)) self = (unsigned)(pc.WorkingSetSize >> 20);
#else
    char v[48];
    if (fileKey("/proc/meminfo", "MemAvailable", v, sizeof v)) avail = (unsigned)(atoll(v) >> 10);
    if (FILE* f = fopen("/proc/self/statm", "r")) {
        unsigned long size = 0, rss = 0;
        if (fscanf(f, "%lu %lu", &size, &rss) == 2)
            self = (unsigned)((unsigned long long)rss * (unsigned long long)sysconf(_SC_PAGESIZE) >> 20);
        fclose(f);
    }
#endif
}

// printf into buf at pos, never past size; pos stays inside the buffer.
template <typename... A>
static void addf(char* buf, int size, int& pos, const char* fmt, A... a) {
    if (pos >= size - 1) return;
    const int n = snprintf(buf + pos, (size_t)(size - pos), fmt, a...);
    pos = n < size - pos ? pos + n : size - 1;
}

// SDL's audio driver and the device's rate: "pipewire, 48000 Hz" / "none".
const char* host_audio_name(void) {
    static char s[48];
    const char* ad = SDL_GetCurrentAudioDriver();
    const int hz = host_audio_hz();
    if (ad && hz) snprintf(s, sizeof s, "%s, %d Hz", ad, hz);
    else snprintf(s, sizeof s, "none");
    return s;
}

// Alt+F1, Help > PC info, Help > PC devices. parts: 1 = the Firmware row, 2 = the PC
// (OS, CPU, memory), 4 = its devices (video, audio, the SD card folder). Returns the
// length written.
int host_hwinfo(char* buf, int size, unsigned parts) {
    static char os[48], cpu[96];
    if (!os[0]) { osName(os, sizeof os); host_cpu_name(cpu, sizeof cpu); }
    int pos = 0;
    if (parts & 1) addf(buf, size, pos, " Firmware       : PC build [v%s]\n", PORT_VERSION);
    if (parts & 2) {
        addf(buf, size, pos, " Host OS        : %s\n", os);
        addf(buf, size, pos, " Host CPU       : %s\n", cpu);
        const int mhz = host_cpu_mhz();
        if (mhz) addf(buf, size, pos, " Host CPU cores : %d, %d MHz\n", SDL_GetCPUCount(), mhz);
        else     addf(buf, size, pos, " Host CPU cores : %d\n", SDL_GetCPUCount());
        const int t = cpuTempX10();
        if (t != INT32_MIN) addf(buf, size, pos, " Host CPU temp  : %d.%d C\n", t / 10, t % 10);
        unsigned total, avail, self;
        memMb(total, avail, self);
        if (avail) addf(buf, size, pos, " Host RAM       : %u MB, %u MB free\n", total, avail);
        else       addf(buf, size, pos, " Host RAM       : %u MB\n", total);
        if (self)  addf(buf, size, pos, " Emulator RAM   : %u MB\n", self);
    }
    if (parts & 4) {
        SDL_DisplayMode dm;
        const char* vd = SDL_GetCurrentVideoDriver();
        if (SDL_GetDesktopDisplayMode(0, &dm) == 0)
            addf(buf, size, pos, " Host video     : %s, %dx%d @%uHz\n", vd ? vd : "?", dm.w, dm.h, host_display_hz());
        else
            addf(buf, size, pos, " Host video     : %s\n", vd ? vd : "?");
        addf(buf, size, pos, " Host audio     : %s\n", host_audio_name());
        // the folder that is the SD card; a long path keeps its tail
        const std::string& r = host_root_dir();
        if (r.size() <= VALUE_W) addf(buf, size, pos, " SD card folder : %s\n", r.c_str());
        else addf(buf, size, pos, " SD card folder : ...%s\n", r.c_str() + (r.size() - (VALUE_W - 3)));
    }
    return pos;
}

// Help > Memory info: the PC's memory and this process's share of it.
int host_meminfo(char* buf, int size) {
    unsigned total, avail, self;
    memMb(total, avail, self);
    int pos = 0;
    addf(buf, size, pos, " PC RAM (%u MB):\n", total);
    if (avail) addf(buf, size, pos, "  Free           : %u MB\n", avail);
    if (self)  addf(buf, size, pos, "  Emulator       : %u MB\n", self);
    return pos;
}

// Help > HID devices: what the PC lends the machine (the board's page lists USB HID).
extern "C" int hid_app_format_devices_info(char* buf, int size) {
    int pos = 0;
    if (size > 0) buf[0] = 0;
    addf(buf, size, pos, " Keyboard       : PC keyboard%s\n",
         host_kbdgrab_on() ? ", grabbed" : "");
    addf(buf, size, pos, "  Ctrl+Alt+G    : %s\n", host_kbdgrab_on() ? "releases it" : "grabs it");
    addf(buf, size, pos, " Mouse          : %s\n",
         host_mousegrab_on() ? "PC mouse, given to the machine" : "not given to the machine");
    addf(buf, size, pos, "  Ctrl+Alt+M    : %s\n", host_mousegrab_on() ? "takes it back" : "gives it");
    for (int i = 0; i < 2; i++) {
        const char* nm = host_pad_name(i);
        char v[VALUE_W + 1];
        snprintf(v, sizeof v, "%s", *nm ? nm : "none");
        addf(buf, size, pos, " Pad %d          : %s\n", i + 1, v);
    }
    return pos;
}
