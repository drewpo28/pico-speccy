#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <cstdint>
extern "C" int _getentropy(void*, size_t) { return -1; }
extern "C" {
extern char __bss_start__[], __bss_end__[];
void initialise_monitor_handles(void);
void __libc_init_array(void);
int main(int, char**);
static char* argv_[8]; static char cmdline[256];
struct SHCmd { char* p; int len; };
static int sh(int op, void* a) { register int r0 asm("r0") = op; register void* r1 asm("r1") = a; asm volatile("bkpt 0xab" : "+r"(r0) : "r"(r1) : "memory"); return r0; }
__attribute__((naked, noreturn)) void _start(void) { asm volatile("ldr sp, =0x10400000\n ldr r0, =0xE000ED88\n ldr r1, [r0]\n orr r1, r1, #(0xF<<20)\n str r1, [r0]\n dsb\n isb\n b start_c\n"); }
__attribute__((used, noreturn)) void start_c(void) {
    memset(__bss_start__, 0, __bss_end__ - __bss_start__);
    initialise_monitor_handles();
    __libc_init_array();
    SHCmd c = { cmdline, (int)sizeof(cmdline) - 1 };
    int argc = 0;
    if (sh(0x15, &c) == 0) { cmdline[c.len] = 0; char* s = cmdline; while (*s && argc < 7) { while (*s == ' ') *s++ = 0; if (!*s) break; argv_[argc++] = s; while (*s && *s != ' ') s++; } }
    exit(main(argc, argv_));
}
}
extern "C" { void* __dso_handle = 0; void _init(void) {} void _fini(void) {} }
extern "C" __attribute__((used)) void fault_c(uint32_t* f) { printf("FAULT pc=%08lx lr=%08lx\n", (unsigned long)f[6], (unsigned long)f[5]); exit(3); }
extern "C" __attribute__((naked)) void fault_entry(void) { asm volatile("tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n ldr sp, =0x103F0000\n b fault_c\n"); }
