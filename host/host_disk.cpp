// Raw SD card for the devices that read the card sector by sector (DivSD, the
// Z-Controller, NeoGS SD) - NOT the firmware's own filesystem, which is a host
// directory (host_fatfs.cpp). Optional: --sd card.img gives them an image (any
// FAT/exFAT volume, tools/host/mksd.sh makes one); without it the folder itself is
// the card, as a virtual FAT32 volume (host_vfat.cpp). Drive 1 = USB stick, never
// present.
//
// Folder card upkeep: a thread mirrors the guest's writes into the folder once the
// guest has been quiet for SYNC_QUIET_MS (vfat_sync), host_sd_card_reset() - the
// devices call it on CMD0 - brings in changes made on the PC, and host_sd_flush()
// runs the last sync at exit / reboot.
//
// The folder card is built in the background: disk_initialize() only checks the folder
// and starts the build, the first raw access waits for it (s_mx). A card reset (CMD0)
// does not: it has nothing to do before the card exists. A big folder on a slow medium
// (58k entries on a phone's SD: ~15 s, 61k under proot: 52 s) used to hold the boot,
// while the firmware's own FatFs (host_fatfs.cpp) never reads the card at all.
#include <cstdint>
#include <cstdio>
#include <string>
#include <cstring>
#include <mutex>
#include <thread>
#include <chrono>
#include <atomic>
#include "host_posix.h"

extern "C" {
#include "ff.h"
#include "diskio.h"
}

const char* host_sd_path = nullptr;
static int s_fd = -1;
static bool s_ro = false;
static bool s_vfat = false;   // no image: the folder itself, as a virtual FAT32 card
static std::mutex s_mx;

const std::string& host_root_dir();
bool vfat_build(const std::string& root);
uint64_t vfat_sectors();
uint64_t vfat_geometry_hint(const std::string& root);
void vfat_read(uint64_t sector, uint8_t* buf, uint32_t count);
void vfat_write(uint64_t sector, const uint8_t* buf, uint32_t count);
bool vfat_sync_due(uint64_t quietMs);
void vfat_sync();
bool vfat_card_reset();

static constexpr uint64_t SYNC_QUIET_MS = 1000;

extern "C" {
extern volatile uint32_t g_disk_write_gen;   // DivMMC's read-ahead drops its windows on a change
void disk_invalidate(void) {}

static bool ensureVfat();
static void startVfatBuild();
// The card size before the build is done (the last run's geometry, vfat_geometry_hint):
// GET_SECTOR_COUNT answers from it without waiting. 0 = none, the ioctl waits.
static std::atomic<uint64_t> s_hintSectors{0};
static std::atomic<bool> s_vfatReady{false};

// True when drive 0 is the folder card (no --sd image): one partition, nothing for
// SdVolumes to list, and reading its MBR would wait for the whole build.
extern "C" bool host_sd_is_folder(void) { return !host_sd_path; }

// PICOSPECCY_NOSD=1: the slot is empty (a card-less board).
bool host_no_sd() { static const bool v = getenv("PICOSPECCY_NOSD") != nullptr; return v; }
DSTATUS disk_initialize(BYTE pdrv) {
    if (pdrv != 0 || host_no_sd()) return STA_NOINIT | STA_NODISK;
    std::lock_guard<std::mutex> lk(s_mx);
    if (!host_sd_path) {
        if (s_vfat) return 0;
        struct stat st;
        if (stat(host_root_dir().c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return STA_NOINIT;
        startVfatBuild();
        return 0;
    }
    if (s_fd < 0) {
        s_fd = open(host_sd_path, O_RDWR | O_BINARY);
        if (s_fd < 0) { s_fd = open(host_sd_path, O_RDONLY | O_BINARY); s_ro = s_fd >= 0; }
        if (s_fd < 0) { fprintf(stderr, "host: no SD image '%s'\n", host_sd_path); return STA_NOINIT | STA_NODISK; }
    }
    return s_ro ? STA_PROTECT : 0;
}
DSTATUS disk_status(BYTE pdrv) {
    if (pdrv != 0 || host_no_sd()) return STA_NOINIT | STA_NODISK;
    if (!host_sd_path) return 0;
    return s_fd < 0 ? STA_NOINIT : (s_ro ? STA_PROTECT : 0);
}
static void syncThread() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        std::lock_guard<std::mutex> lk(s_mx);
        if (vfat_sync_due(SYNC_QUIET_MS)) vfat_sync();
    }
}
static bool ensureVfat() {
    if (!s_vfat) {
        s_vfat = vfat_build(host_root_dir());
        static bool started = false;
        if (s_vfat && !started) { started = true; std::thread(syncThread).detach(); }
    }
    return s_vfat;
}
// Caller holds s_mx. The thread takes s_mx for the whole build: every raw access
// (and host_sd_flush at exit) queues behind it, then finds s_vfat set.
static void startVfatBuild() {
    static bool started = false;
    if (started) return;
    started = true;
    s_hintSectors = vfat_geometry_hint(host_root_dir());
    std::thread([] {
        const auto t0 = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lk(s_mx);
        ensureVfat();
        s_vfatReady = true;
        fprintf(stderr, "host: folder card built in the background, %.2f s\n",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }).detach();
}

// The guest reset the card (CMD0 from DivMMC / Z-Controller / NeoGS SD).
void host_sd_card_reset(void) {
    if (host_sd_path) return;
    // Still building: nothing to sync (a guest write waits for the build) and nothing
    // to rescan (the build is scanning). Waiting on s_mx here held the emulator for
    // the whole build: TS-Conf's Z-Controller sends CMD0 at boot, and a 61k-entry
    // folder under proot took 52 s, a black machine behind the boot prompt.
    if (!s_vfatReady) return;
    const auto t0 = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(s_mx);
        if (s_vfat && vfat_card_reset()) g_disk_write_gen++;
    }
    // How often the guest resets the card and what it costs it: some drivers send
    // CMD0 before every file operation. One line per 5 s at most.
    static uint32_t n = 0;
    static uint64_t us = 0, maxUs = 0;
    static auto lastLog = t0;
    const uint64_t d = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - t0).count();
    n++; us += d; if (d > maxUs) maxUs = d;
    if (std::chrono::steady_clock::now() - lastLog > std::chrono::seconds(5)) {
        fprintf(stderr, "host: card reset (CMD0) x%u, %.1f ms total, max %.1f ms\n", n, us / 1000.0, maxUs / 1000.0);
        n = 0; us = maxUs = 0;
        lastLog = std::chrono::steady_clock::now();
    }
}

// The last guest writes into the folder before the process exits or restarts.
void host_sd_flush(void) {
    if (host_sd_path || !s_vfat) return;
    std::lock_guard<std::mutex> lk(s_mx);
    vfat_sync();
}
// PICOSPECCY_DISKLOG=1: one line per card access with the presented frame (who reads
// or writes the card, and when: guest SD traffic against picture changes).
extern uint32_t host_presented;
static bool disk_log() { static const bool v = getenv("PICOSPECCY_DISKLOG") != nullptr; return v; }
// PICOSPECCY_SDBUSY_US=N: a card that programs every written block for N us, as a
// real one does after disk_write() returns. The next access waits it out, as the
// board's _select() -> wait_ready() does; sd_card_busy() reports it (DivMMC's
// post-write busy poll, sdcard.c on the board).
static uint32_t sd_busy_us() { static const uint32_t v = getenv("PICOSPECCY_SDBUSY_US") ? (uint32_t)atoi(getenv("PICOSPECCY_SDBUSY_US")) : 0; return v; }
static std::chrono::steady_clock::time_point s_busyUntil;
static void sd_wait_ready() {
    if (!sd_busy_us()) return;
    const auto now = std::chrono::steady_clock::now();
    if (now >= s_busyUntil) return;
    if (disk_log()) fprintf(stderr, "host: disk f=%u wait-ready %u us\n", host_presented,
        (unsigned)std::chrono::duration_cast<std::chrono::microseconds>(s_busyUntil - now).count());
    std::this_thread::sleep_until(s_busyUntil);
}
extern "C" int sd_card_busy(void) {
    // PICOSPECCY_SDBUSY_NOPOLL=1: the guest never sees the busy (the old behaviour, A/B)
    static const bool nopoll = getenv("PICOSPECCY_SDBUSY_NOPOLL") != nullptr;
    return !nopoll && sd_busy_us() && std::chrono::steady_clock::now() < s_busyUntil;
}
DRESULT disk_read(BYTE pdrv, BYTE* buff, LBA_t sector, UINT count) {
    if (pdrv != 0) return RES_NOTRDY;
    sd_wait_ready();
    if (disk_log()) fprintf(stderr, "host: disk f=%u rd %u+%u\n", host_presented, (unsigned)sector, count);
    std::lock_guard<std::mutex> lk(s_mx);
    if (!host_sd_path) {
        if (!ensureVfat()) return RES_NOTRDY;
        vfat_read(sector, buff, count);
        return RES_OK;
    }
    if (s_fd < 0) return RES_NOTRDY;
    const ssize_t n = pread(s_fd, buff, (size_t)count * 512, (off_t)sector * 512);
    if (n < 0) return RES_ERROR;
    if ((size_t)n < (size_t)count * 512) memset(buff + n, 0, (size_t)count * 512 - n);
    return RES_OK;
}
DRESULT disk_write(BYTE pdrv, const BYTE* buff, LBA_t sector, UINT count) {
    if (pdrv != 0) return RES_NOTRDY;
    if (disk_log()) fprintf(stderr, "host: disk f=%u wr %u+%u\n", host_presented, (unsigned)sector, count);
    sd_wait_ready();
    if (sd_busy_us()) s_busyUntil = std::chrono::steady_clock::now() + std::chrono::microseconds(sd_busy_us() * count);
    std::lock_guard<std::mutex> lk(s_mx);
    g_disk_write_gen++;
    if (!host_sd_path) {
        if (!ensureVfat()) return RES_NOTRDY;
        vfat_write(sector, buff, count);
        return RES_OK;
    }
    if (s_fd < 0) return RES_NOTRDY;
    if (s_ro) return RES_WRPRT;
    const ssize_t n = pwrite(s_fd, buff, (size_t)count * 512, (off_t)sector * 512);
    return n == (ssize_t)count * 512 ? RES_OK : RES_ERROR;
}
DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void* buff) {
    if (pdrv != 0) return RES_NOTRDY;
    if (!host_sd_path && cmd == GET_SECTOR_COUNT && !s_vfatReady && s_hintSectors) {
        *(LBA_t*)buff = (LBA_t)s_hintSectors.load();   // the build keeps this geometry
        return RES_OK;
    }
    std::lock_guard<std::mutex> lk(s_mx);
    if (!host_sd_path) {
        if (!ensureVfat()) return RES_NOTRDY;
        switch (cmd) {
        case CTRL_SYNC: return RES_OK;
        case GET_SECTOR_COUNT: *(LBA_t*)buff = (LBA_t)vfat_sectors(); return RES_OK;
        case GET_SECTOR_SIZE: *(WORD*)buff = 512; return RES_OK;
        case GET_BLOCK_SIZE: *(DWORD*)buff = 1; return RES_OK;
        default: return RES_PARERR;
        }
    }
    if (s_fd < 0) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC: fsync(s_fd); return RES_OK;
    case GET_SECTOR_COUNT: { struct stat st; fstat(s_fd, &st); *(LBA_t*)buff = (LBA_t)(st.st_size / 512); return RES_OK; }
    case GET_SECTOR_SIZE: *(WORD*)buff = 512; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD*)buff = 1; return RES_OK;
    default: return RES_PARERR;
    }
}
}
