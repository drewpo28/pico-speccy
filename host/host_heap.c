// The emulator's own heap at a fixed address above 0x20000000 (0x30000000 on Windows,
// 0x100000000 on Linux).
//
// Every malloc/new of the program comes from dlmalloc (external/dlmalloc) over one
// region reserved at HEAP_BASE. Two reasons:
//  - Windows: the emulator tells ROM from RAM by address (below 0x11000000 is flash,
//    see host_platform.cpp), and the Windows process heap sits at low addresses;
//  - both systems: the reboot inside the process (host_reboot.cpp) puts .data, .bss
//    and this heap back to what they were before the emulator started. That works
//    only if the libraries (SDL, the C runtime, X11, the GL driver) keep THEIR memory
//    elsewhere: on Linux the functions below are hidden, so only the program itself
//    binds to them and libstdc++ is linked in (host/CMakeLists.txt).
// Memory the C runtime allocated itself (strdup, realpath, ...) is still the
// runtime's: free/realloc hand it back there.
#include <stddef.h>

// Linux: the kernel puts the program break (glibc's own heap) at a random place up to
// 1 GB above .bss, so 0x30000000 may be taken (it was: brk at 0x32299000).
#ifdef _WIN32
#define HEAP_BASE ((char*)0x30000000)
#else
#define HEAP_BASE ((char*)0x100000000)
#endif
#define HEAP_SIZE ((size_t)1 << 30)

static char* s_brk;      // end of what dlmalloc owns
static char* s_commit;   // end of the committed part (Windows; = s_brk elsewhere)

#ifdef _WIN32
#include <windows.h>
#define COMMIT_STEP ((size_t)1 << 20)

// The gap section of win/pico-speccy.ld gets its characteristics from this:
// uninitialized ("b"), writable ("w") - so the 16 MB PSRAM window inside it is
// committed read/write memory with no bytes in the .exe.
__asm__(".section .hpad,\"bw\"\n\t.space 16\n\t.text");

static void* host_sbrk(ptrdiff_t inc) {
    if (!s_brk) {
        if (!VirtualAlloc(HEAP_BASE, HEAP_SIZE, MEM_RESERVE, PAGE_READWRITE)) {
            static const char msg[] = "host: cannot reserve the heap at 0x30000000\n";
            DWORD w;
            WriteFile(GetStdHandle(STD_ERROR_HANDLE), msg, sizeof msg - 1, &w, NULL);
            ExitProcess(1);
        }
        s_brk = s_commit = HEAP_BASE;
    }
    if (inc < 0 || s_brk + inc > HEAP_BASE + HEAP_SIZE) return (void*)-1;
    char* const old = s_brk;
    char* const need = s_brk + inc;
    if (need > s_commit) {
        size_t n = ((size_t)(need - s_commit) + COMMIT_STEP - 1) & ~(COMMIT_STEP - 1);
        if (s_commit + n > HEAP_BASE + HEAP_SIZE) n = (size_t)(HEAP_BASE + HEAP_SIZE - s_commit);
        if (!VirtualAlloc(s_commit, n, MEM_COMMIT, PAGE_READWRITE)) return (void*)-1;
        s_commit += n;
    }
    s_brk = need;
    return old;
}
#define HID
#else
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <malloc.h>
#include <sys/mman.h>
#include <unistd.h>
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#define HID __attribute__((visibility("hidden")))

static void* host_sbrk(ptrdiff_t inc) {
    if (!s_brk) {
        void* p = mmap(HEAP_BASE, HEAP_SIZE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
        if (p != (void*)HEAP_BASE) {
            static const char msg[] = "host: cannot reserve the heap at 0x100000000\n";
            if (write(2, msg, sizeof msg - 1)) {}
            _exit(1);
        }
        s_brk = s_commit = HEAP_BASE;
    }
    if (inc < 0 || s_brk + inc > HEAP_BASE + HEAP_SIZE) return (void*)-1;
    char* const old = s_brk;
    s_brk += inc;
    s_commit = s_brk;
    return old;
}
#endif

// dlmalloc's own Windows build insists on VirtualAlloc'd segments anywhere; built as
// a POSIX one it takes MORECORE (the region above) and pthread locks.
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>
#include <time.h>
#include <sys/timeb.h>
#include <sched.h>
#include <pthread.h>
#include <strings.h>
#include <errno.h>
#include <string.h>
#undef FORCEINLINE
#define FORCEINLINE inline
#ifdef _WIN32
#define STRUCT_MALLINFO_DECLARED 1   // host_config.h has it, same fields
#else
#define HAVE_USR_INCLUDE_MALLOC_H 1
#endif
#define USE_DL_PREFIX 1
#define HAVE_MMAP 0
#define HAVE_MORECORE 1
#define MORECORE host_sbrk
#define MORECORE_CONTIGUOUS 1
#define MORECORE_CANNOT_TRIM 1
#define USE_LOCKS 1
#ifdef _WIN32
#define LACKS_SYS_MMAN_H 1
#define LACKS_SYS_PARAM_H 1
#endif
#pragma push_macro("WIN32")
#pragma push_macro("_WIN32")
#undef WIN32
#undef _WIN32
#include "dlmalloc/malloc.c"
#pragma pop_macro("_WIN32")
#pragma pop_macro("WIN32")

static int inHeap(void* p) { return (char*)p >= HEAP_BASE && (char*)p < HEAP_BASE + HEAP_SIZE; }

#ifdef _WIN32
static FARPROC crtFn(const char* name) {
    HMODULE m = GetModuleHandleA("msvcrt.dll");
    if (!m) m = GetModuleHandleA("ucrtbase.dll");
    return m ? GetProcAddress(m, name) : NULL;
}
static void crtFree(void* p) {
    static void (*f)(void*);
    if (!f) f = (void (*)(void*))crtFn("free");
    if (f) f(p);
}
static void* crtRealloc(void* p, size_t n) {
    static void* (*r)(void*, size_t);
    if (!r) r = (void* (*)(void*, size_t))crtFn("realloc");
    return r ? r(p, n) : NULL;
}
#else
void __libc_free(void*);
void* __libc_realloc(void*, size_t);
#define crtFree __libc_free
#define crtRealloc __libc_realloc
#endif

// The firmware asks for the free heap before nearly every allocation of its own
// (Buffer::palloc -> getLargestAllocatable -> mallinfo), and dlmallinfo() walks every
// chunk of the heap: with the card of a big SD folder in it (39000 entries) one TLS
// handshake - thousands of bignum allocations - took 20 s (2026-12-29). So the bytes
// in use are counted here as they come and go, and mallinfo() answers from that.
static size_t s_inuse, s_chunks;
static void* took(void* p) {
    if (p) {
        __atomic_add_fetch(&s_inuse, dlmalloc_usable_size(p), __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_chunks, 1, __ATOMIC_RELAXED);
    }
    return p;
}
static void gave(void* p) {
    __atomic_sub_fetch(&s_inuse, dlmalloc_usable_size(p), __ATOMIC_RELAXED);
    __atomic_sub_fetch(&s_chunks, 1, __ATOMIC_RELAXED);
}

HID void* malloc(size_t n) { return took(dlmalloc(n)); }
HID void* calloc(size_t a, size_t b) { return took(dlcalloc(a, b)); }
HID void free(void* p) {
    if (!p) return;
    if (inHeap(p)) { gave(p); dlfree(p); } else crtFree(p);
}
HID void* realloc(void* p, size_t n) {
    if (p && !inHeap(p)) return crtRealloc(p, n);
    if (!p) return took(dlmalloc(n));
    const size_t was = dlmalloc_usable_size(p);
    void* q = dlrealloc(p, n);
    if (q) {   // n == 0 frees p and returns NULL only when it fails: p then stays counted
        __atomic_sub_fetch(&s_inuse, was, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_inuse, dlmalloc_usable_size(q), __ATOMIC_RELAXED);
    }
    return q;
}
// What the firmware's heap probes read (OSDMain getFreeHeap): free = what dlmalloc
// took from the region minus what is in use and one size word per chunk.
HID struct mallinfo mallinfo(void) {
    struct mallinfo mi;
    memset(&mi, 0, sizeof mi);
    const size_t foot = dlmalloc_footprint();
    const size_t used = __atomic_load_n(&s_inuse, __ATOMIC_RELAXED) +
                        __atomic_load_n(&s_chunks, __ATOMIC_RELAXED) * sizeof(size_t);
    mi.arena = (int)foot;
    mi.uordblks = (int)(used < foot ? used : foot);
    mi.fordblks = (int)(used < foot ? foot - used : 0);
    return mi;
}
#ifdef _WIN32
void* sbrk(ptrdiff_t inc) { return inc ? (void*)-1 : (void*)(s_brk ? s_brk : HEAP_BASE); }
// Aligned operator new on mingw.
void* _aligned_malloc(size_t n, size_t a) { return took(dlmemalign(a, n)); }
void _aligned_free(void* p) { free(p); }
#else
HID void* memalign(size_t a, size_t n) { return took(dlmemalign(a, n)); }
HID void* aligned_alloc(size_t a, size_t n) { return took(dlmemalign(a, n)); }
HID void* valloc(size_t n) { return took(dlmemalign((size_t)sysconf(_SC_PAGESIZE), n)); }
HID int posix_memalign(void** pp, size_t a, size_t n) { const int r = dlposix_memalign(pp, a, n); if (!r) took(*pp); return r; }
HID size_t malloc_usable_size(void* p) { return p && inHeap(p) ? dlmalloc_usable_size(p) : 0; }
#endif

// ---- the reboot inside the process (host_reboot.cpp) -----------------------------------
// The heap as it is now: bytes in use from HEAP_BASE, and where it ends / is committed.
size_t host_heap_used(void) { return s_brk ? (size_t)(s_brk - HEAP_BASE) : 0; }
void host_heap_save(void* dst) { if (s_brk) memcpy(dst, HEAP_BASE, (size_t)(s_brk - HEAP_BASE)); }
void host_heap_top(char** top, char** commit) { *top = s_brk; *commit = s_commit; }
// Puts the first `n` bytes back and gives everything above them (up to oldTop /
// oldCommit, read before .data went back) to the system, zeroed. s_brk / s_commit
// already hold their saved values again.
void host_heap_rewind(const void* src, size_t n, char* oldTop, char* oldCommit) {
    if (!s_brk) return;
    memcpy(HEAP_BASE, src, n);
#ifdef _WIN32
    (void)oldTop;
    if (oldCommit > s_commit) VirtualFree(s_commit, (size_t)(oldCommit - s_commit), MEM_DECOMMIT);
    if (s_commit > HEAP_BASE + n) memset(HEAP_BASE + n, 0, (size_t)(s_commit - (HEAP_BASE + n)));
#else
    (void)oldCommit;
    if (oldTop > HEAP_BASE + n) {
        const size_t pg = (size_t)sysconf(_SC_PAGESIZE);
        char* const a = (char*)(((size_t)(HEAP_BASE + n) + pg - 1) & ~(pg - 1));
        char* const e = (char*)(((size_t)oldTop + pg - 1) & ~(pg - 1));
        if (a > HEAP_BASE + n) memset(HEAP_BASE + n, 0, (size_t)(a - (HEAP_BASE + n)));
        if (e > a) madvise(a, (size_t)(e - a), MADV_DONTNEED);   // anonymous memory reads back as zeros
    }
#endif
}
