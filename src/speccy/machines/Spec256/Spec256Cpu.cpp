// Spec256: the eight plane CPUs as one executor (Spec256.h). A register is a uint64_t, byte
// i = plane i, so logic is one operation for all and arithmetic is SWAR.
//
// Only what a plane owns is computed: A F(C) BC DE HL IX IY and the shadows. Flags other
// than Carry are the master's from before the instruction (they matter to PUSH AF and DAA
// only). Values the planes cannot know - port input, I, R - are the master's result.
#include "Spec256.h"
#if FLASH_16MB
#include "Spec256Int.h"
#include "speccy/z80/z80.h"
#include "speccy/z80/CPU.h"
#include "speccy/core/MemESP.h"
#include "app/Debug.h"
#include <string.h>
#if HOST_BUILD
#include <stdlib.h>
#include <stdio.h>
#endif

namespace Spec256 {

static constexpr uint64_t L01 = 0x0101010101010101ull;
static constexpr uint64_t L7F = 0x7F7F7F7F7F7F7F7Full;
static constexpr uint64_t L80 = 0x8080808080808080ull;
static constexpr uint64_t LFE = 0xFEFEFEFEFEFEFEFEull;

enum { B, C, D, E, H, L, M_, A };
static uint64_t r[8];                     // by the opcode's register number; [6] unused
static uint64_t rx[8];                    // shadow set
static uint64_t ix[2], iy[2];             // [0] = high, [1] = low
static uint64_t cf, cfx;                  // Carry per plane, 0 / 1

static struct {
    uint16_t pc, sp, bc, de, hl, ix, iy;
    uint8_t f, bank;
    bool halted, iff1;
    uint8_t op[8];
} P;                                      // the master before the instruction

S256_INLINE uint64_t add8(uint64_t a, uint64_t b, uint64_t cin, uint64_t& cout) {
    const uint64_t s = ((a & L7F) + (b & L7F) + cin) ^ ((a ^ b) & L80);
    cout = (((a & b) | ((a | b) & ~s)) >> 7) & L01;
    return s;
}
S256_INLINE uint64_t sub8(uint64_t a, uint64_t b, uint64_t bin, uint64_t& bout) {
    uint64_t c;
    const uint64_t s = add8(a, ~b, bin ^ L01, c);
    bout = c ^ L01;
    return s;
}

S256_INLINE uint64_t* cell(uint16_t a) {
    const uint8_t bank = a < 0x8000 ? 5 : a < 0xC000 ? 2 : P.bank;
    return g_planes[bank] ? g_planes[bank] + (a & 0x3FFF) : nullptr;
}
// A read inside a game's windows (MiSTer spec256_core.vhd, rule_hit / addr_diverge): the first
// rule that hits wins; every plane reads at its own address unless one of them is in the ROM.
S256_HOT static __attribute__((noinline)) uint64_t rdRuled(uint16_t a, const uint64_t* pair, int d) {
    const uint8_t* o = P.op;                          // the last opcode byte fetched in an M1 cycle
    while (o < P.op + 4 && (*o == 0xDD || *o == 0xFD)) o++;
    const uint8_t op = (*o == 0xED || (*o == 0xCB && o == P.op)) ? o[1] : *o, page = a >> 8;
    const uint64_t* const m = cell(a);
    const uint64_t v = m ? *m : bcast(MemESP::readbyte(a));
    if (g_rules->noIndex && (pair == ix || pair == iy)) pair = nullptr;
    for (int i = 0; i < g_rules->n; i++) {
        const auto& q = g_rules->rule[i];
        if (page < q.lo || page > q.hi || (!((op ^ q.op) & q.mask)) == (bool)q.neg) continue;
        const uint64_t x = bcast(q.xorv);
        if (!pair) return v ^ x;
        uint64_t own = 0;
        for (int k = 0; k < 64; k += 8) {
            const uint16_t at = (uint16_t)((((pair[0] >> k) & 255) << 8 | ((pair[1] >> k) & 255)) + d);
            const uint64_t* const c = at < 0x4000 ? nullptr : cell(at);
            if (!c) return v ^ x;
            own |= *c & (0xFFull << k);
        }
        return own ^ x;
    }
    // A table of mirrored bits the converter found (Karabas core, docs/SIMD.md 1.1): own addresses
    // while all stay in the master's page and the word there is plain data, not graphics.
    if (pair && (page == g_rules->table[0] || page == g_rules->table[1] || page == g_rules->table[2])
        && pair[0] == bcast(page) && v == bcast((uint8_t)v)) {
        uint64_t own = 0;
        for (int k = 0; k < 64; k += 8)
            own |= *cell((uint16_t)(page << 8 | ((pair[1] >> k) & 255))) & (0xFFull << k);
        return own;
    }
    return v;
}
// `pair` = the planes' register pair the address came from ([0] high, [1] low), d = the IX / IY offset.
S256_HOT static uint64_t rd(uint16_t a, const uint64_t* pair = nullptr, int d = 0) {
    if (g_rules && a >= 0x4000) return rdRuled(a, pair, d);
    if (a >= 0x4000) if (const uint64_t* p = cell(a)) return *p;
    if (a >= g_romFrom && MemESP::romInUse < 2)
        if (const uint64_t* p = g_rom[MemESP::romInUse]) {
            const uint64_t v = p[a - g_romFrom];
            if (v || !g_romHoles) return v;
        }
    return bcast(MemESP::readbyte(a));    // the rest of the ROM has no colour
}
S256_HOT static void wr(uint16_t a, uint64_t v) {
    if (a < 0x4000) return;
    const uint8_t bank = a < 0x8000 ? 5 : a < 0xC000 ? 2 : P.bank;
    uint64_t* const pl = g_planes[bank];
    if (!pl) return;
    const uint16_t off = a & 0x3FFF;
    pl[off] = v;
    if (off < 0x1B00 && (bank | 2) == 7) markScreen(off);
}
S256_INLINE void push16(uint16_t v) {
    wr((uint16_t)(P.sp - 1), bcast(v >> 8));
    wr((uint16_t)(P.sp - 2), bcast((uint8_t)v));
}

S256_INLINE void step16(uint64_t& hi, uint64_t& lo, int d) {
    uint64_t c;
    if (d > 0) { lo = add8(lo, L01, 0, c); hi = add8(hi, 0, c, c); }
    else       { lo = sub8(lo, L01, 0, c); hi = sub8(hi, 0, c, c); }
}

S256_HOT static void alu(unsigned y, uint64_t v) {
    uint64_t c;
    switch (y) {
        case 0: r[A] = add8(r[A], v, 0, cf); break;
        case 1: c = cf; r[A] = add8(r[A], v, c, cf); break;
        case 2: r[A] = sub8(r[A], v, 0, cf); break;
        case 3: c = cf; r[A] = sub8(r[A], v, c, cf); break;
        case 4: r[A] &= v; cf = 0; break;
        case 5: r[A] ^= v; cf = 0; break;
        case 6: r[A] |= v; cf = 0; break;
        case 7: sub8(r[A], v, 0, cf); break;
    }
}

// RLC RRC RL RR SLA SRA SLL SRL
S256_HOT static uint64_t shift(unsigned y, uint64_t v) {
    const uint64_t top = (v >> 7) & L01, low = v & L01, in = cf;
    const uint64_t left = (v << 1) & LFE, right = (v >> 1) & L7F;
    switch (y) {
        case 0: cf = top; return left | top;
        case 1: cf = low; return right | (low << 7);
        case 2: cf = top; return left | in;
        case 3: cf = low; return right | (in << 7);
        case 4: cf = top; return left;
        case 5: cf = low; return right | (v & L80);
        case 6: cf = top; return left | L01;
        default: cf = low; return right;
    }
}
// CB xx on a value; false = BIT, nothing to store
S256_HOT static bool cbOp(uint8_t op, uint64_t& v) {
    const unsigned y = (op >> 3) & 7;
    switch (op >> 6) {
        case 0: v = shift(y, v); return true;
        case 1: return false;
        case 2: v &= ~bcast(1u << y); return true;
        default: v |= bcast(1u << y); return true;
    }
}

S256_HOT static void daa() {
    const bool n = P.f & 0x02, h = P.f & 0x10;
    uint64_t a = 0, c = 0;
    for (int i = 0; i < 64; i += 8) {
        uint8_t v = (uint8_t)(r[A] >> i), d = 0, cy = (uint8_t)(cf >> i) & 1;
        if (h || (v & 0x0F) > 9) d = 6;
        if (cy || v > 0x99) { d |= 0x60; cy = 1; }
        v = n ? v - d : v + d;
        a |= (uint64_t)v << i;
        c |= (uint64_t)cy << i;
    }
    r[A] = a; cf = c;
}

S256_HOT static uint8_t masterReg(unsigned y) {
    switch (y) {
        case B: return Z80::getRegBC() >> 8;
        case C: return (uint8_t)Z80::getRegBC();
        case D: return Z80::getRegDE() >> 8;
        case E: return (uint8_t)Z80::getRegDE();
        case H: return Z80::getRegHL() >> 8;
        case L: return (uint8_t)Z80::getRegHL();
        default: return Z80::getRegA();
    }
}

S256_HOT static void edOp(uint8_t op, const uint8_t* ip) {
    const unsigned y = (op >> 3) & 7, z = op & 7, p = y >> 1;
    const uint16_t nn = ip[0] | (ip[1] << 8);
    if ((op >> 6) == 2 && y >= 4 && z < 4) {          // block operations, one turn a call
        const int d = (y & 1) ? -1 : 1;
        switch (z) {
            case 0:
                wr(P.de, rd(P.hl, &r[H]));
                step16(r[H], r[L], d); step16(r[D], r[E], d); step16(r[B], r[C], -1);
                break;
            case 1:
                step16(r[H], r[L], d); step16(r[B], r[C], -1);
                break;
            default: {                                // INx / OUTx
                uint64_t c;
                if (z == 2 && P.hl >= 0x4000) wr(P.hl, bcast(MemESP::readbyte(P.hl)));
                r[B] = sub8(r[B], L01, 0, c);
                step16(r[H], r[L], d);
                cf = bcast(Z80::isCarryFlag() ? 1 : 0);
            }
        }
        return;
    }
    if ((op >> 6) != 1) return;                       // NOP
    uint64_t c;
    switch (z) {
        case 0: if (y != 6) r[y] = bcast(masterReg(y)); break;
        case 2: {
            const uint64_t hi = p == 3 ? bcast(P.sp >> 8) : r[p * 2];
            const uint64_t lo = p == 3 ? bcast((uint8_t)P.sp) : r[p * 2 + 1];
            if (y & 1) { c = cf; r[L] = add8(r[L], lo, c, c); r[H] = add8(r[H], hi, c, cf); }
            else       { c = cf; r[L] = sub8(r[L], lo, c, c); r[H] = sub8(r[H], hi, c, cf); }
            break;
        }
        case 3:
            if (y & 1) {
                if (p != 3) { r[p * 2 + 1] = rd(nn); r[p * 2] = rd((uint16_t)(nn + 1)); }
            } else {
                wr(nn, p == 3 ? bcast((uint8_t)P.sp) : r[p * 2 + 1]);
                wr((uint16_t)(nn + 1), p == 3 ? bcast(P.sp >> 8) : r[p * 2]);
            }
            break;
        case 4: r[A] = sub8(0, r[A], 0, cf); break;
        case 7:
            if (y == 2 || y == 3) r[A] = bcast(Z80::getRegA());     // LD A,I / LD A,R
            else if (y == 4 || y == 5) {                            // RRD / RLD
                const uint64_t lo = 0x0F0F0F0F0F0F0F0Full, m = rd(P.hl, &r[H]), a = r[A];
                if (y == 4) {
                    r[A] = (a & ~lo) | (m & lo);
                    wr(P.hl, ((m >> 4) & lo) | ((a & lo) << 4));
                } else {
                    r[A] = (a & ~lo) | ((m >> 4) & lo);
                    wr(P.hl, ((m & lo) << 4) | (a & lo));
                }
            }
            break;
    }
}

// The opcodes after which a mono-arithmetic game takes the master's A (MiSTer writes_acc /
// writes_acc_ed). AND / XOR / OR with a register are not among them: they move pixels.
S256_HOT static bool writesAcc(uint8_t op) {
    if (op >= 0x80 && op <= 0x9F) return true;
    switch (op) {
        case 0xC6: case 0xCE: case 0xD6: case 0xDE: case 0xE6: case 0xEE: case 0xF6:
        case 0x3C: case 0x3D: case 0x27: case 0x3E: case 0xDB: return true;
    }
    return false;
}
S256_HOT static bool writesAccEd(uint8_t op) {
    return (op & 0xC7) == 0x44 || op == 0x57 || op == 0x5F || op == 0x78;
}

S256_HOT static void exec(uint16_t spAfter) {
    const uint8_t* ip = P.op;
    uint8_t op = *ip++;
    const uint64_t* idx = nullptr;                    // IX / IY in place of HL
    uint16_t idxM = 0;
    while (op == 0xDD || op == 0xFD) {
        if (ip >= P.op + 4) return;                   // a run of prefixes: they do nothing
        idx = op == 0xDD ? ix : iy;
        idxM = op == 0xDD ? P.ix : P.iy;
        op = *ip++;
    }
    uint64_t* const HL = idx ? const_cast<uint64_t*>(idx) : &r[H];     // [0] high, [1] low
    auto reg = [&](unsigned n) __attribute__((always_inline)) -> uint64_t& { return (n == H || n == L) ? HL[n - H] : r[n]; };
    auto mem = [&]() __attribute__((always_inline)) -> uint16_t { return idx ? (uint16_t)(idxM + (int8_t)*ip++) : P.hl; };
    auto rdm = [&](uint16_t a) __attribute__((always_inline)) { return rd(a, HL, (int8_t)(a - (idx ? idxM : P.hl))); };

    if (op == 0xCB) {
        const uint16_t a = mem();
        const uint8_t o = *ip++;
        const unsigned z = o & 7;
        if (idx || z == 6) {
            uint64_t v = rdm(a);
            if (!cbOp(o, v)) return;
            wr(a, v);
            if (z != 6) r[z] = v;
        } else cbOp(o, r[z]);
        return;
    }
    if (op == 0xED) {
        const uint8_t o = *ip++;
        edOp(o, ip);
        if (g_monoArith && writesAccEd(o)) r[A] = bcast(Z80::getRegA());
        return;
    }

    const unsigned x = op >> 6, y = (op >> 3) & 7, z = op & 7, p = y >> 1;
    uint64_t c;
    if (x == 1) {
        if (op == 0x76) return;
        if (z == 6) r[y] = rdm(mem());
        else if (y == 6) wr(mem(), r[z]);
        else reg(y) = reg(z);
    } else if (x == 2) {
        alu(y, z == 6 ? rdm(mem()) : reg(z));
    } else if (x == 0) {
        const uint16_t nn = ip[0] | (ip[1] << 8);
        uint64_t* const rp = p == 2 ? HL : &r[p * 2];  // p 3 = SP, handled apart
        switch (z) {
            case 0:
                if (y == 1) { c = r[A]; r[A] = rx[A]; rx[A] = c; c = cf; cf = cfx; cfx = c; }
                else if (y == 2) r[B] = sub8(r[B], L01, 0, c);
                break;
            case 1:
                if (y & 1) {
                    const uint64_t hi = p == 3 ? bcast(P.sp >> 8) : rp[0];
                    const uint64_t lo = p == 3 ? bcast((uint8_t)P.sp) : rp[1];
                    HL[1] = add8(HL[1], lo, 0, c);
                    HL[0] = add8(HL[0], hi, c, cf);
                } else if (p != 3) { rp[0] = bcast(nn >> 8); rp[1] = bcast((uint8_t)nn); }
                break;
            case 2:
                switch (y) {
                    case 0: wr(P.bc, r[A]); break;
                    case 1: r[A] = rd(P.bc, &r[B]); break;
                    case 2: wr(P.de, r[A]); break;
                    case 3: r[A] = rd(P.de, &r[D]); break;
                    case 4: wr(nn, HL[1]); wr((uint16_t)(nn + 1), HL[0]); break;
                    case 5: HL[1] = rd(nn); HL[0] = rd((uint16_t)(nn + 1)); break;
                    case 6: wr(nn, r[A]); break;
                    case 7: r[A] = rd(nn); break;
                }
                break;
            case 3: if (p != 3) step16(rp[0], rp[1], (y & 1) ? -1 : 1); break;
            case 4: case 5: {
                const uint16_t a = y == 6 ? mem() : 0;
                const uint64_t v = y == 6 ? rdm(a) : reg(y);
                const uint64_t n = z == 4 ? add8(v, L01, 0, c) : sub8(v, L01, 0, c);
                if (y == 6) wr(a, n); else reg(y) = n;
                break;
            }
            case 6:
                if (y == 6) { const uint16_t a = mem(); wr(a, bcast(*ip++)); }
                else reg(y) = bcast(*ip++);
                break;
            case 7:
                switch (y) {
                    case 0: case 1: case 2: case 3: r[A] = shift(y, r[A]); break;
                    case 4: daa(); break;
                    case 5: r[A] = ~r[A]; break;
                    case 6: cf = L01; break;
                    case 7: cf ^= L01; break;
                }
                break;
        }
    } else {
        switch (z) {
            case 1:
                if (!(y & 1)) {                        // POP
                    const uint64_t lo = rd(P.sp), hi = rd((uint16_t)(P.sp + 1));
                    if (p == 3) { r[A] = hi; cf = lo & L01; }
                    else { uint64_t* q = p == 2 ? HL : &r[p * 2]; q[0] = hi; q[1] = lo; }
                } else if (p == 1) {                   // EXX
                    for (int i = B; i <= L; i++) { c = r[i]; r[i] = rx[i]; rx[i] = c; }
                }
                break;
            case 3:
                if (y == 3) r[A] = bcast(Z80::getRegA());              // IN A,(n)
                else if (y == 4) {                                     // EX (SP),HL
                    const uint64_t lo = rd(P.sp), hi = rd((uint16_t)(P.sp + 1));
                    wr(P.sp, HL[1]); wr((uint16_t)(P.sp + 1), HL[0]);
                    HL[1] = lo; HL[0] = hi;
                } else if (y == 5) {                                   // EX DE,HL (never IX / IY)
                    c = r[D]; r[D] = r[H]; r[H] = c;
                    c = r[E]; r[E] = r[L]; r[L] = c;
                }
                break;
            case 4:
                if (spAfter == (uint16_t)(P.sp - 2)) push16((uint16_t)(P.pc + (ip - P.op) + 2));
                break;
            case 5:
                if (y & 1) push16((uint16_t)(P.pc + (ip - P.op) + 2));     // CALL nn
                else if (p == 3) {
                    wr((uint16_t)(P.sp - 1), r[A]);
                    wr((uint16_t)(P.sp - 2), bcast(P.f & 0xFE) | cf);
                } else {
                    const uint64_t* q = p == 2 ? HL : &r[p * 2];
                    wr((uint16_t)(P.sp - 1), q[0]); wr((uint16_t)(P.sp - 2), q[1]);
                }
                break;
            case 6: alu(y, bcast(*ip++)); break;
            case 7: push16((uint16_t)(P.pc + (ip - P.op))); break;     // RST
        }
    }
    if (g_monoArith && writesAcc(op)) r[A] = bcast(Z80::getRegA());
}

#if HOST_BUILD
// PICOSPECCY_S256CHECK=1: with the planes loaded as plain copies of the RAM every plane must
// equal the master after every instruction, registers and memory. The one test that covers
// the whole instruction set on real games.
static uint32_t s_bad, s_steps, s_frames;
static uint32_t s_seen[4][8];                         // opcodes met: base, CB, ED, DD/FD
static void checkRegs() {
    struct { const char* n; uint64_t v; uint8_t m; } t[] = {
        {"A", r[A], Z80::getRegA()}, {"CF", cf, Z80::isCarryFlag()},
        {"B", r[B], masterReg(B)}, {"C", r[C], masterReg(C)}, {"D", r[D], masterReg(D)},
        {"E", r[E], masterReg(E)}, {"H", r[H], masterReg(H)}, {"L", r[L], masterReg(L)},
        {"IXH", ix[0], (uint8_t)(Z80::getRegIX() >> 8)}, {"IXL", ix[1], (uint8_t)Z80::getRegIX()},
        {"IYH", iy[0], (uint8_t)(Z80::getRegIY() >> 8)}, {"IYL", iy[1], (uint8_t)Z80::getRegIY()},
        {"A'", rx[A], (uint8_t)(Z80::getRegAFx() >> 8)}, {"CF'", cfx, (uint8_t)(Z80::getRegAFx() & 1)},
        {"H'", rx[H], (uint8_t)(Z80::getRegHLx() >> 8)}, {"L'", rx[L], (uint8_t)Z80::getRegHLx()},
    };
    s_steps++;
    bool bad = false;
    for (auto& e : t) if (e.v != bcast(e.m)) {
        if (s_bad < 20)
            Debug::log("[S256] CHECK %s: plane %016llX master %02X at %04X op %02X %02X %02X %02X", e.n,
                       (unsigned long long)e.v, e.m, P.pc, P.op[0], P.op[1], P.op[2], P.op[3]);
        bad = true;
    }
    if (bad) { s_bad++; cpuReset(); }
    const bool xy = P.op[0] == 0xDD || P.op[0] == 0xFD;
    const int k = P.op[0] == 0xCB ? 1 : P.op[0] == 0xED ? 2 : xy ? 3 : 0;
    const uint8_t o = k ? P.op[1] : P.op[0];
    s_seen[k][o >> 5] |= 1u << (o & 31);
}
// PICOSPECCY_S256CHECK=fuzz: random code and registers every other frame (games and one
// random program alone settle into a loop and leave most opcodes out).
static void fuzzSeed() {
    static uint32_t x = 2463534242u;
    auto rnd = []() { x ^= x << 13; x ^= x >> 17; x ^= x << 5; return x >> 8; };
    for (int b = 0; b < 8; b++) if (g_planes[b]) {
        uint8_t* ram = MemESP::ram[b].direct();
        for (int i = 0; i < 16384; i++) {
            uint8_t v = (uint8_t)rnd();
            if (v == 0x76) v = 0;                     // HALT ends the fun with DI
            else if ((v & 0x1F) == 0x1F) v = (const uint8_t[]){0xCB, 0xED, 0xDD, 0xFD}[rnd() & 3];
            ram[i] = v; g_planes[b][i] = bcast(v);
        }
    }
    repaintAll();
    Z80::setRegPC((uint16_t)(0x8000 | rnd())); Z80::setRegSP((uint16_t)(0x4000 + rnd() % 0xC000));
    Z80::setRegAF((uint16_t)rnd()); Z80::setRegAFx((uint16_t)rnd()); Z80::setRegIX((uint16_t)rnd());
    Z80::setRegIY((uint16_t)rnd()); Z80::setRegBCx((uint16_t)rnd()); Z80::setRegHLx((uint16_t)rnd());
    Z80::setHalted(false); Z80::setIFF1(true); Z80::setIFF2(true);
    cpuReset();
}
void frameEnd() {
    dropModes();
    bgSelect();
    if (!g_check) return;
    static const bool fuzz = !strcmp(getenv("PICOSPECCY_S256CHECK"), "fuzz");
    s_frames++;
    if (fuzz && !(s_frames & 1)) fuzzSeed();
    if (s_frames % 250) return;
    uint32_t m = 0;
    for (int b = 0; b < 8; b++) if (g_planes[b]) {
        const uint8_t* ram = MemESP::ram[b].direct();
        for (int i = 0; i < 16384; i++) if (g_planes[b][i] != bcast(ram[i])) {
            if (m++ < 4) Debug::log("[S256] CHECK mem bank %d %04X: plane %016llX master %02X", b, i,
                                    (unsigned long long)g_planes[b][i], ram[i]);
        }
    }
    int n[4] = {};
    for (int k = 0; k < 4; k++) for (int i = 0; i < 8; i++) n[k] += __builtin_popcount(s_seen[k][i]);
    Debug::log("[S256] CHECK frame %u: %u instructions, %u bad, %u bad bytes; opcodes seen %d, CB %d, ED %d, DD/FD %d",
               s_frames, s_steps, s_bad, m, n[0], n[1], n[2], n[3]);
    if (fuzz) for (int k = 0; k < 4; k++) {
        std::string miss;
        char t[4];
        for (int i = 0; i < 256; i++) if (!(s_seen[k][i >> 5] >> (i & 31) & 1)) { snprintf(t, sizeof t, " %02X", i); miss += t; }
        Debug::log("[S256] CHECK not met, %s:%s", (const char*[]){"base", "CB", "ED", "DD/FD"}[k], miss.c_str());
    }
}
#else
void frameEnd() { dropModes(); bgSelect(); }
#endif

void cpuReset() {
    for (int i = 0; i < 8; i++) if (i != M_) r[i] = bcast(masterReg(i));
    const uint16_t ixm = Z80::getRegIX(), iym = Z80::getRegIY(), af = Z80::getRegAFx();
    const uint16_t s[3] = { Z80::getRegBCx(), Z80::getRegDEx(), Z80::getRegHLx() };
    ix[0] = bcast(ixm >> 8); ix[1] = bcast((uint8_t)ixm);
    iy[0] = bcast(iym >> 8); iy[1] = bcast((uint8_t)iym);
    for (int i = 0; i < 3; i++) { rx[i * 2] = bcast(s[i] >> 8); rx[i * 2 + 1] = bcast((uint8_t)s[i]); }
    rx[A] = bcast(af >> 8);
    cf = bcast(Z80::isCarryFlag() ? 1 : 0);
    cfx = bcast(af & 1);
}

void cpuRegs(uint64_t* v, bool set) {
    auto io = [&](uint64_t& q) { if (set) q = *v; else *v = q; v++; };
    for (uint64_t& q : r) io(q);
    for (uint64_t& q : rx) io(q);
    for (uint64_t& q : ix) io(q);
    for (uint64_t& q : iy) io(q);
    io(cf); io(cfx);
}

S256_INLINE void before() {
    P.halted = Z80::isHalted();
    P.iff1 = Z80::isIFF1();
    P.sp = Z80::getRegSP();
    P.bank = MemESP::bankLatch & 7;
    if (P.halted) return;
    P.pc = Z80::getRegPC();
    P.bc = Z80::getRegBC(); P.de = Z80::getRegDE(); P.hl = Z80::getRegHL();
    P.ix = Z80::getRegIX(); P.iy = Z80::getRegIY();
    P.f = Z80::getFlags();
    // Straight off the page: seven readbyte() calls an instruction were 19 % of core0
    // (PC profile on the board, 2026-12-19).
    const uint8_t slot = P.pc >> 13;
    const uint8_t* const page = MemESP::ramCurrent[slot];
    const uint16_t off = P.pc & 0x1FFF;
    if (__builtin_expect(page && off <= 0x1FF8 && (slot > 1 || !(MemESP::overlayCount | MemESP::divmmc_mapped)), 1)) {
        memcpy(P.op, page + off, 8);
        return;
    }
    for (int i = 0; i < 4; i++) P.op[i] = MemESP::readbyte((uint16_t)(P.pc + i));
    if (P.op[1] == 0xDD || P.op[1] == 0xFD)           // a run of prefixes: the operands come later
        for (int i = 4; i < 7; i++) P.op[i] = MemESP::readbyte((uint16_t)(P.pc + i));
}

S256_INLINE void after() {
    // The only way IFF1 drops by itself is an accepted interrupt (checkINT at the end of
    // execute()): it pushed the PC after this instruction.
    const uint16_t sp = Z80::getRegSP();
    const bool intTaken = P.iff1 && !Z80::isIFF1() && (P.halted || P.op[0] != 0xF3);
    if (!P.halted) exec(intTaken ? (uint16_t)(sp + 2) : sp);
    if (intTaken) {
        wr(sp, bcast(MemESP::readbyte(sp)));
        wr((uint16_t)(sp + 1), bcast(MemESP::readbyte((uint16_t)(sp + 1))));
    }
#if HOST_BUILD
    if (g_check) checkRegs();
#endif
}

S256_HOT void frameHot() {
    while (CPU::tstates < CPU::statesInFrame) {
        before();
        do { Z80::execute(); } while (!Z80::atInstrBoundary());
        after();
    }
}

} // namespace Spec256
#endif // FLASH_16MB
