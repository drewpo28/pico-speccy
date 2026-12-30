// The firmware reboot (F12, a new SD folder, a settings reboot) inside the running
// process: the window, the renderer and the sound server connection stay, so nothing
// disappears from the screen.
//
// The firmware expects a reboot to start everything from scratch (app/WarmBoot.h says
// the same of the board: .data / .bss / the heap / every C++ object). So the main
// thread takes a copy of .data + .bss and of the program's own heap (host_heap.c)
// right before the first emulator thread starts, and a reboot is:
//   1. the emulator's threads stop: the one that asked parks itself, the others park
//      at their next safe point (host_park_point) or are removed after 150 ms;
//   2. what they left open is closed: files, directories, sockets (the wrappers
//      below know them; -Wl,--wrap in host/CMakeLists.txt);
//   3. .data, .bss and the heap go back to the copy;
//   4. host_main.cpp starts the emulator threads again.
// Memory of the libraries (SDL, the C runtime, X11, the GL driver) is not touched:
// they allocate elsewhere. Nothing here may be used by them as a callback target
// across a reboot except code.
//
// PICOSPECCY_REBOOT_EXEC=1 keeps the old way: the process restarts itself.
//
// No firmware headers here: windows.h cannot meet them (host_posix.h).
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/types.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <io.h>
extern "C" char __data_start__[], __bss_end__[];
#define IMG_LO __data_start__
#define IMG_HI __bss_end__
typedef DWORD ThreadNum;
static ThreadNum threadNum() { return GetCurrentThreadId(); }
static void* osAlloc(size_t n) { return VirtualAlloc(nullptr, n ? n : 1, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
static void napMs(unsigned ms) { Sleep(ms); }
static uint64_t nowMs() { return GetTickCount64(); }
#else
#include <csignal>
#include <ctime>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
extern "C" char __data_start[], _end[];
#define IMG_LO __data_start
#define IMG_HI _end
typedef pid_t ThreadNum;
static ThreadNum threadNum() { return (pid_t)syscall(SYS_gettid); }
static void* osAlloc(size_t n) {
    void* p = mmap(nullptr, n ? n : 1, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}
static void napMs(unsigned ms) { timespec t = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L }; nanosleep(&t, nullptr); }
static uint64_t nowMs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
#endif

extern "C" {
size_t host_heap_used(void);
void host_heap_save(void* dst);
void host_heap_top(char** top, char** commit);
void host_heap_rewind(const void* src, size_t n, char* oldTop, char* oldCommit);
void hs_close_all(void);   // host_sock.cpp

volatile int host_reboot_req = 0;   // a reboot was asked for: the main loop does it
}

// ---- what survives the reboot ----------------------------------------------------------
// One block, saved around the copy-back (it lives in .bss like everything else).
enum : int { S_FREE = 0, S_STARTING, S_RUNNING, S_PARKED, S_EXITING, S_KILLING };
struct Slot {
    int state;
    uint32_t gen;
    void* (*fn)(void*);
    void* arg;
    ThreadNum num;
#ifdef _WIN32
    HANDLE h;
#endif
};
static constexpr int SLOTS = 512;
static struct Keep {
    bool marked;
    uint32_t gen;          // +1 per reboot: a thread of an older one must not run
    uint32_t count;        // reboots done
    ThreadNum mainNum;
    char* dataSnap; size_t dataLen;
    char* heapSnap; size_t heapLen;
    Keep* spare;           // where this block waits while .bss goes back
    char root[4096];       // the SD folder picked since the start ("" = as started)
    Slot slots[SLOTS];
} K;

static bool cas(int& v, int from, int to) {
    return __atomic_compare_exchange_n(&v, &from, to, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
static int get(const int& v) { return __atomic_load_n(&v, __ATOMIC_SEQ_CST); }

// ---- the emulator's threads: every pthread_create of the program comes through here ----
static void threadDie() {
#ifdef _WIN32
    TerminateThread(GetCurrentThread(), 0);
#else
    syscall(SYS_exit, 0);
#endif
    for (;;) napMs(1000);
}
static void parkForever() {
    for (;;) {
#ifdef _WIN32
        Sleep(INFINITE);
#else
        pause();
#endif
    }
}
static Slot* mySlot() {
    const ThreadNum me = threadNum();
    for (Slot& s : K.slots) if (get(s.state) != S_FREE && s.num == me) return &s;
    return nullptr;
}
extern "C" void host_park(void) {
    if (!K.marked || threadNum() == K.mainNum) return;
    if (Slot* s = mySlot()) cas(s->state, S_RUNNING, S_PARKED);
    parkForever();
}
// A safe point of an emulator thread: no locks of its own held.
extern "C" void host_park_point(void) { if (host_reboot_req) host_park(); }

static void* tramp(void* p) {
    Slot* s = (Slot*)p;
    if (s->gen != K.gen) threadDie();   // created right before a reboot, started after it
    s->num = threadNum();
#ifdef _WIN32
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s->h, 0, FALSE, DUPLICATE_SAME_ACCESS);
#endif
    if (!cas(s->state, S_STARTING, S_RUNNING)) threadDie();
    if (host_reboot_req) host_park();
    void* r = s->fn(s->arg);
    if (cas(s->state, S_RUNNING, S_EXITING)) {
#ifdef _WIN32
        if (s->h) CloseHandle(s->h);
        s->h = nullptr;
#endif
        s->num = 0;
        __atomic_store_n(&s->state, (int)S_FREE, __ATOMIC_SEQ_CST);
    } else parkForever();   // the reboot has taken this thread: it removes it
    return r;
}
extern "C" int __real_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
extern "C" int __wrap_pthread_create(pthread_t* th, const pthread_attr_t* at, void* (*fn)(void*), void* arg) {
    if (!K.marked) return __real_pthread_create(th, at, fn, arg);
    Slot* s = nullptr;
    for (Slot& c : K.slots) if (cas(c.state, S_FREE, S_STARTING)) { s = &c; break; }
    if (!s) return __real_pthread_create(th, at, fn, arg);
    s->fn = fn; s->arg = arg; s->gen = K.gen; s->num = 0;
    const int rc = __real_pthread_create(th, at, tramp, s);
    if (rc) __atomic_store_n(&s->state, (int)S_FREE, __ATOMIC_SEQ_CST);
    return rc;
}

#ifndef _WIN32
static int s_killSig;
static void killHandler(int) { syscall(SYS_exit, 0); }
#endif

static void stopThreads() {
    // Up to 150 ms for them to reach a safe point.
    const uint64_t t0 = nowMs();
    for (;;) {
        bool busy = false;
        for (Slot& s : K.slots) { const int st = get(s.state); if (st == S_RUNNING || st == S_STARTING || st == S_EXITING) busy = true; }
        if (!busy || nowMs() - t0 > 150) break;
        napMs(1);
    }
    unsigned parked = 0, forced = 0;
    for (Slot& s : K.slots) {
        const bool wasParked = get(s.state) == S_PARKED;
        if (!cas(s.state, S_PARKED, S_KILLING) && !cas(s.state, S_RUNNING, S_KILLING)) continue;
        if (wasParked) parked++; else forced++;
#ifdef _WIN32
        if (s.h) {
            TerminateThread(s.h, 0);
            WaitForSingleObject(s.h, 500);
            CloseHandle(s.h);
        }
#else
        const pid_t pid = getpid();
        if (s.num > 0 && syscall(SYS_tgkill, pid, s.num, s_killSig) == 0) {
            const uint64_t k0 = nowMs();
            while (syscall(SYS_tgkill, pid, s.num, 0) == 0 && nowMs() - k0 < 500) napMs(1);
        }
#endif
    }
    fprintf(stderr, "host: reboot in place: %u emulator thread(s) parked, %u stopped where they were\n", parked, forced);
}

// ---- files, directories: what the emulator opened and did not close --------------------
static constexpr int FDS = 8192;
static uint8_t s_fd[FDS];      // 1 = open(), 2 = behind a FILE
static DIR* s_dir[256];
static void fdSet(int fd, uint8_t v) { if (K.marked && fd >= 0 && fd < FDS) s_fd[fd] = v; }
static void fdClear(int fd) { if (fd >= 0 && fd < FDS) s_fd[fd] = 0; }

extern "C" {
int __real_open(const char*, int, ...);
int __real_close(int);
FILE* __real_fopen(const char*, const char*);
int __real_fclose(FILE*);
DIR* __real_opendir(const char*);
int __real_closedir(DIR*);

int __wrap_open(const char* path, int flags, ...) {
    int mode = 0;
    if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap); }
    const int fd = __real_open(path, flags, mode);
    fdSet(fd, 1);
    return fd;
}
int __wrap_close(int fd) { fdClear(fd); return __real_close(fd); }
FILE* __wrap_fopen(const char* path, const char* mode) {
    FILE* f = __real_fopen(path, mode);
    if (f) fdSet(fileno(f), 2);
    return f;
}
int __wrap_fclose(FILE* f) { if (f) fdClear(fileno(f)); return __real_fclose(f); }
DIR* __wrap_opendir(const char* path) {
    DIR* d = __real_opendir(path);
    if (d && K.marked) for (DIR*& s : s_dir) if (!s) { s = d; break; }
    return d;
}
int __wrap_closedir(DIR* d) {
    for (DIR*& s : s_dir) if (s == d) { s = nullptr; break; }
    return __real_closedir(d);
}
#ifndef _WIN32
int __real_inotify_init1(int);
int __wrap_inotify_init1(int flags) { const int fd = __real_inotify_init1(flags); fdSet(fd, 1); return fd; }
#endif
}

static void closeLeftovers() {
    hs_close_all();
    // A FILE may be locked by a thread that is gone, and its buffer may still hold
    // data: the stream is left alone and its descriptor is pointed at the null device,
    // so nothing it writes later lands in a file that got the same number.
#ifdef _WIN32
    const int nul = __real_open("NUL", O_RDWR);
#else
    const int nul = __real_open("/dev/null", O_RDWR);
#endif
    unsigned files = 0, dirs = 0;
    for (int fd = 0; fd < FDS; fd++) {
        if (!s_fd[fd] || fd == nul) continue;
        files++;
        if (s_fd[fd] == 2 && nul >= 0) dup2(nul, fd);
        else __real_close(fd);
    }
    if (nul >= 0) __real_close(nul);
    for (DIR* d : s_dir) {
        if (!d) continue;
        dirs++;
#ifdef _WIN32
        __real_closedir(d);       // mingw's own: no lock in it
#else
        __real_close(dirfd(d));   // glibc's DIR has a lock: only the descriptor goes
#endif
    }
    if (files || dirs) fprintf(stderr, "host: reboot in place: %u file(s), %u director(ies) left open, closed\n", files, dirs);
}

// ---- the API of host_main.cpp / host_platform.cpp --------------------------------------
extern "C" int host_reboot_marked(void) { return K.marked; }
extern "C" unsigned host_reboot_count(void) { return K.count; }
extern "C" const char* host_reboot_root(void) { return K.root; }
extern "C" void host_reboot_set_root(const char* dir) { snprintf(K.root, sizeof K.root, "%s", dir ? dir : ""); }

// Main thread, when no emulator thread exists yet. False: reboots restart the process.
extern "C" int host_reboot_mark(void) {
    if (getenv("PICOSPECCY_REBOOT_EXEC") || K.marked) return K.marked;
    (void)pthread_self();   // the runtime's record of this thread exists before the copy
#ifndef _WIN32
    s_killSig = SIGRTMIN + 6;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = killHandler;
    sigaction(s_killSig, &sa, nullptr);
#endif
    const size_t dataLen = (size_t)(IMG_HI - IMG_LO), heapLen = host_heap_used();
    char* const d = (char*)osAlloc(dataLen);
    char* const h = (char*)osAlloc(heapLen);
    Keep* const spare = (Keep*)osAlloc(sizeof(Keep));
    if (!d || !h || !spare || !heapLen) return 0;
    K.dataSnap = d; K.dataLen = dataLen;
    K.heapSnap = h; K.heapLen = heapLen;
    K.spare = spare;
    K.mainNum = threadNum();
    K.gen = 1;
    K.marked = true;
    if (host_heap_used() != heapLen) { K.marked = false; return 0; }   // something allocated in between
    host_heap_save(h);
    memcpy(d, IMG_LO, dataLen);
    fprintf(stderr, "host: reboots run in place (%u KB of data, %u KB of heap kept)\n",
            (unsigned)(dataLen >> 10), (unsigned)(heapLen >> 10));
    return 1;
}

// Main thread: the emulator is taken down and its memory goes back to the copy.
// Returns with host_reboot_req = 0 and no emulator thread alive.
extern "C" void host_reboot_apply(void) {
    stopThreads();
    closeLeftovers();
    fflush(stderr);
    // From here to the end nothing may allocate, lock or keep a pointer into the heap.
    char* top; char* commit;
    host_heap_top(&top, &commit);
    Keep* const spare = K.spare;
    char* const dataSnap = K.dataSnap; const size_t dataLen = K.dataLen;
    char* const heapSnap = K.heapSnap; const size_t heapLen = K.heapLen;
    memcpy(spare, &K, sizeof K);
    memcpy(IMG_LO, dataSnap, dataLen);
    memcpy(&K, spare, sizeof K);
    host_heap_rewind(heapSnap, heapLen, top, commit);
    memset(K.slots, 0, sizeof K.slots);
    K.gen++;
    K.count++;
}
