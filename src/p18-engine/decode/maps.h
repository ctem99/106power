// The opcode maps, written from Intel's manual (R/docs/x86/325462-sdm-combined.pdf, "SDM"; pages are those of the PDF
// file): Tables A-2 to A-6, pp. 2995-3008, and A-7 to A-22, pp. 3009-3017, with the pages of the single instructions
// for operand sizes and for "NP" (p. 688: 66, F2, F3 not allowed). One line for each opcode with its form. What the
// presented processor lacks and what the maps leave blank, but for ffreep, has no line and is #UD; so are the
// instructions that raise #UD for a program there: ud1, ud0 (p. 2026), rsm (outside SMM), those of VMX, SMX and MONITOR,
// which CPUID does not name.
#pragma once
#include "insn.h"

namespace p18::maps {

// How an operand is found. The capital letters are the manual's (SDM pp. 2989-2990).
enum method : u8 {
    m_none, m_E, m_G, m_M, m_RM /* gpr of 32 bits, or memory */, m_RVM /* gpr of the operand size, or memory */, m_R, m_Z /* gpr in the opcode */,
    m_acc, m_cl, m_dx, m_one, m_I /* zero-extended */, m_Is /* sign-extended */, m_J, m_O, m_X, m_Y, m_A, m_S, m_seg,
    m_C, m_D, m_P, m_Q, m_N, m_V, m_W, m_U, m_xmm0, m_st0, m_sti,
};
// Its size; the small letters are the manual's (SDM pp. 2990-2991) where it has one.
enum width : u8 {
    w_0, w_b, w_w, w_d, w_q, w_dq, w_v, w_y, w_z, w_yy /* 64, with REX.W 128 */, w_n /* 32, in 64-bit mode 64 */, w_t /* 80 */,
    w_x /* 512 bytes */, w_env /* 14, 28 bytes */, w_sav /* 94, 108 bytes */, w_p, w_s, w_a,
};
struct code {
    u8 how, size;
};
constexpr code __{m_none, w_0};
constexpr code Eb{m_E, w_b}, Ew{m_E, w_w}, Ed{m_E, w_d}, Ev{m_E, w_v}, Ez{m_E, w_z}, Ey{m_E, w_y}, Gb{m_G, w_b}, Gd{m_G, w_d},
    Gv{m_G, w_v}, Gw{m_G, w_w}, Gy{m_G, w_y}, RdMb{m_RM, w_b}, RdMw{m_RM, w_w}, RvMw{m_RVM, w_w}, Rn{m_R, w_n};
constexpr code M0{m_M, w_0}, Mb{m_M, w_b}, Md{m_M, w_d}, Mw{m_M, w_w}, Mq{m_M, w_q}, Mdq{m_M, w_dq}, My{m_M, w_y}, Myy{m_M, w_yy},
    Mt{m_M, w_t}, Mx{m_M, w_x}, Menv{m_M, w_env}, Msav{m_M, w_sav}, Mp{m_M, w_p}, Ms{m_M, w_s}, Ma{m_M, w_a};
constexpr code Zb{m_Z, w_b}, Zv{m_Z, w_v}, AL{m_acc, w_b}, rAX{m_acc, w_v}, eAX{m_acc, w_z}, AX{m_acc, w_w}, CL{m_cl, w_b},
    DX{m_dx, w_w}, one{m_one, w_b};
constexpr code Ib{m_I, w_b}, Iw{m_I, w_w}, Isb{m_Is, w_b}, Iz{m_Is, w_z}, Iv{m_Is, w_v}, Jb{m_J, w_b}, Jz{m_J, w_z};
constexpr code Ob{m_O, w_b}, Ov{m_O, w_v}, Xb{m_X, w_b}, Xv{m_X, w_v}, Xz{m_X, w_z}, Yb{m_Y, w_b}, Yv{m_Y, w_v}, Yz{m_Y, w_z}, Ap{m_A, w_p};
constexpr code Sw{m_S, w_w}, ES{m_seg, seg_es}, CS{m_seg, seg_cs}, SS{m_seg, seg_ss}, DS{m_seg, seg_ds}, FS{m_seg, seg_fs},
    GS{m_seg, seg_gs}, Cn{m_C, w_n}, Dn{m_D, w_n};
constexpr code Pq{m_P, w_q}, Qd{m_Q, w_d}, Qq{m_Q, w_q}, Nq{m_N, w_q}, V{m_V, w_dq}, W{m_W, w_dq}, Ww{m_W, w_w}, Wd{m_W, w_d},
    Wq{m_W, w_q}, U{m_U, w_dq}, XMM0{m_xmm0, w_dq};
constexpr code ST{m_st0, w_t}, STi{m_sti, w_t};

// Which mandatory prefix a line needs. `any`: none of 66, F2, F3 chooses the instruction; 66 is the operand size and
// F2, F3 say something to string instructions only.
enum column : u8 { any, np, p66, pF3, pF2 };

// What a line wants of the ModR/M byte (SDM Table A-6: "mem", "11B", the digit, the r/m value in parentheses).
enum extension : u8 { x_free, x_digit, x_mem, x_reg, x_byte, x_only_mem, x_only_reg };
struct ext {
    u8 kind, value;
};
constexpr ext all{x_free, 0}, mem{x_only_mem, 0}, reg{x_only_reg, 0};
constexpr ext n(u8 digit) { return {x_digit, digit}; }
constexpr ext mem_n(u8 digit) { return {x_mem, digit}; }
constexpr ext reg_n(u8 digit) { return {x_reg, digit}; }
constexpr ext is(u8 modrm) { return {x_byte, modrm}; }

enum flag : u16 {
    lockable = 1,     // takes F0 when its destination is memory (SDM p. 1269)
    repeats = 2,      // a string instruction: F3, F2 matter
    d64 = 4,          // superscript d64: 64 bits by default in 64-bit mode, 16 with 66 (SDM p. 2994)
    f64 = 8,          // superscript f64: always 64 bits in 64-bit mode
    by_size = 16,     // three operations, for 16, 32, 64 bits
    by_w = 32,        // two operations, without and with REX.W
    by_address = 64,  // three operations, for address sizes 16, 32, 64
    only32 = 128,     // superscript i64
    only64 = 256,     // superscript o64
    rex_b = 512,      // only with REX.B
    max32 = 1024,     // no 64-bit operand
    no_mod = 2048,    // the mod field is ignored (SDM pp. 1321, 1324)
    of_byte = 4096,   // works on AL or AH, which no operand names
};

struct entry {
    u8 opcode;
    u8 column;
    ext modrm;
    u16 op;
    u8 family;
    code operands[3];
    u16 flags = 0;
};

#define E(opcode, column, modrm, op, family, a, b, c, flags) \
    entry{opcode, column, modrm, op_##op, family_##family, {a, b, c}, flags}

// the sixteen conditions in the order of their numbers
#define CONDITIONS(X) \
    X(0, o) X(1, no) X(2, b) X(3, ae) X(4, e) X(5, ne) X(6, be) X(7, a) X(8, s) X(9, ns) X(10, p) X(11, np) X(12, l) \
    X(13, ge) X(14, le) X(15, g)
// the arithmetic of rows 0 to 3
#define ARITHMETIC(base, op, lock) \
    E(base + 0, any, all, op, arithmetic, Eb, Gb, __, lock), E(base + 1, any, all, op, arithmetic, Ev, Gv, __, lock), \
    E(base + 2, any, all, op, arithmetic, Gb, Eb, __, 0), E(base + 3, any, all, op, arithmetic, Gv, Ev, __, 0), \
    E(base + 4, any, all, op, arithmetic, AL, Isb, __, 0), E(base + 5, any, all, op, arithmetic, rAX, Iz, __, 0)
#define GROUP1(opcode, a, b, mode) \
    E(opcode, any, n(0), add, arithmetic, a, b, __, lockable | mode), E(opcode, any, n(1), or, arithmetic, a, b, __, lockable | mode), \
    E(opcode, any, n(2), adc, arithmetic, a, b, __, lockable | mode), E(opcode, any, n(3), sbb, arithmetic, a, b, __, lockable | mode), \
    E(opcode, any, n(4), and, arithmetic, a, b, __, lockable | mode), E(opcode, any, n(5), sub, arithmetic, a, b, __, lockable | mode), \
    E(opcode, any, n(6), xor, arithmetic, a, b, __, lockable | mode), E(opcode, any, n(7), cmp, arithmetic, a, b, __, mode)
#define GROUP2(opcode, a, b) \
    E(opcode, any, n(0), rol, shifts, a, b, __, 0), E(opcode, any, n(1), ror, shifts, a, b, __, 0), \
    E(opcode, any, n(2), rcl, shifts, a, b, __, 0), E(opcode, any, n(3), rcr, shifts, a, b, __, 0), \
    E(opcode, any, n(4), shl, shifts, a, b, __, 0), E(opcode, any, n(5), shr, shifts, a, b, __, 0), \
    E(opcode, any, n(7), sar, shifts, a, b, __, 0)
#define GROUP3(opcode, a, imm) \
    E(opcode, any, n(0), test, arithmetic, a, imm, __, 0), E(opcode, any, n(2), not, arithmetic, a, __, __, lockable), \
    E(opcode, any, n(3), neg, arithmetic, a, __, __, lockable), E(opcode, any, n(4), mul, muldiv, a, __, __, 0), \
    E(opcode, any, n(5), imul, muldiv, a, __, __, 0), E(opcode, any, n(6), div, muldiv, a, __, __, 0), \
    E(opcode, any, n(7), idiv, muldiv, a, __, __, 0)
#define EIGHT(X, base) X(base + 0) X(base + 1) X(base + 2) X(base + 3) X(base + 4) X(base + 5) X(base + 6) X(base + 7)

// Tables A-2, A-6
constexpr entry one_byte[] = {
    ARITHMETIC(0x00, add, lockable),
    E(0x06, any, all, push, system, ES, __, __, only32), E(0x07, any, all, pop, system, ES, __, __, only32),
    ARITHMETIC(0x08, or, lockable),
    E(0x0E, any, all, push, system, CS, __, __, only32),
    ARITHMETIC(0x10, adc, lockable),
    E(0x16, any, all, push, system, SS, __, __, only32), E(0x17, any, all, pop, system, SS, __, __, only32),
    ARITHMETIC(0x18, sbb, lockable),
    E(0x1E, any, all, push, system, DS, __, __, only32), E(0x1F, any, all, pop, system, DS, __, __, only32),
    ARITHMETIC(0x20, and, lockable),
    E(0x27, any, all, daa, arithmetic, __, __, __, only32),
    ARITHMETIC(0x28, sub, lockable),
    E(0x2F, any, all, das, arithmetic, __, __, __, only32),
    ARITHMETIC(0x30, xor, lockable),
    E(0x37, any, all, aaa, arithmetic, __, __, __, only32),
    ARITHMETIC(0x38, cmp, 0),
    E(0x3F, any, all, aas, arithmetic, __, __, __, only32),
#define X(o) E(o, any, all, inc, arithmetic, Zv, __, __, only32),
    EIGHT(X, 0x40)
#undef X
#define X(o) E(o, any, all, dec, arithmetic, Zv, __, __, only32),
    EIGHT(X, 0x48)
#undef X
#define X(o) E(o, any, all, push, moves, Zv, __, __, d64),
    EIGHT(X, 0x50)
#undef X
#define X(o) E(o, any, all, pop, moves, Zv, __, __, d64),
    EIGHT(X, 0x58)
#undef X
    E(0x60, any, all, pusha, moves, __, __, __, by_size | only32), E(0x61, any, all, popa, moves, __, __, __, by_size | only32),
    E(0x62, any, mem, bound, control, Gv, Ma, __, only32),       // with mod = 11B an EVEX prefix
    E(0x63, any, all, movsxd, moves, Gv, Ez, __, only64),        // with 66 the source is a word: SDM p. 1409
    E(0x63, any, all, arpl, system, Ew, Gw, __, only32),
    E(0x68, any, all, push, moves, Iz, __, __, d64), E(0x69, any, all, imul, muldiv, Gv, Ev, Iz, 0),
    E(0x6A, any, all, push, moves, Isb, __, __, d64), E(0x6B, any, all, imul, muldiv, Gv, Ev, Isb, 0),
    E(0x6C, any, all, insb, system, Yb, DX, __, repeats), E(0x6D, any, all, insw, system, Yz, DX, __, repeats | by_size | max32),
    E(0x6E, any, all, outsb, system, DX, Xb, __, repeats), E(0x6F, any, all, outsw, system, DX, Xz, __, repeats | by_size | max32),
#define X(c, name) E(0x70 + c, any, all, j##name, control, Jb, __, __, f64),
    CONDITIONS(X)
#undef X
    GROUP1(0x80, Eb, Isb, 0), GROUP1(0x81, Ev, Iz, 0), GROUP1(0x82, Eb, Isb, only32), GROUP1(0x83, Ev, Isb, 0),
    E(0x84, any, all, test, arithmetic, Eb, Gb, __, 0), E(0x85, any, all, test, arithmetic, Ev, Gv, __, 0),
    E(0x86, any, mem, xchg, atomics, Eb, Gb, __, lockable), E(0x86, any, reg, xchg, moves, Eb, Gb, __, 0),
    E(0x87, any, mem, xchg, atomics, Ev, Gv, __, lockable), E(0x87, any, reg, xchg, moves, Ev, Gv, __, 0),
    E(0x88, any, all, mov, moves, Eb, Gb, __, 0), E(0x89, any, all, mov, moves, Ev, Gv, __, 0),
    E(0x8A, any, all, mov, moves, Gb, Eb, __, 0), E(0x8B, any, all, mov, moves, Gv, Ev, __, 0),
    E(0x8C, any, n(0), mov, misc, RvMw, Sw, __, 0), E(0x8C, any, n(1), mov, misc, RvMw, Sw, __, 0),
    E(0x8C, any, n(2), mov, misc, RvMw, Sw, __, 0), E(0x8C, any, n(3), mov, misc, RvMw, Sw, __, 0),
    E(0x8C, any, n(4), mov, misc, RvMw, Sw, __, 0), E(0x8C, any, n(5), mov, misc, RvMw, Sw, __, 0),
    E(0x8D, any, mem, lea, moves, Gv, M0, __, 0),
    E(0x8E, any, n(0), mov, system, Sw, RdMw, __, 0), E(0x8E, any, n(2), mov, system, Sw, RdMw, __, 0),   // not CS: SDM p. 1320
    E(0x8E, any, n(3), mov, system, Sw, RdMw, __, 0), E(0x8E, any, n(4), mov, misc, Sw, RdMw, __, 0),
    E(0x8E, any, n(5), mov, misc, Sw, RdMw, __, 0),
    E(0x8F, any, n(0), pop, moves, Ev, __, __, d64),
    E(0x90, any, all, xchg, moves, rAX, Zv, __, rex_b), E(0x90, pF3, all, pause, misc, __, __, __, 0),
    E(0x90, any, all, nop, misc, __, __, __, 0),                 // whatever 66 and REX.W say: SDM p. 2865
#define X(o) E(o, any, all, xchg, moves, rAX, Zv, __, 0),
    X(0x91) X(0x92) X(0x93) X(0x94) X(0x95) X(0x96) X(0x97)
#undef X
    E(0x98, any, all, cbw, moves, rAX, __, __, by_size), E(0x99, any, all, cwd, moves, rAX, __, __, by_size),
    E(0x9A, any, all, callf, system, Ap, __, __, only32), E(0x9B, any, all, fwait, x87, __, __, __, 0),
    E(0x9C, any, all, pushfw, arithmetic, __, __, __, by_size | d64), E(0x9D, any, all, popfw, arithmetic, __, __, __, by_size | d64),
    E(0x9E, any, all, sahf, arithmetic, __, __, __, of_byte), E(0x9F, any, all, lahf, arithmetic, __, __, __, of_byte),
    E(0xA0, any, all, mov, moves, AL, Ob, __, 0), E(0xA1, any, all, mov, moves, rAX, Ov, __, 0),
    E(0xA2, any, all, mov, moves, Ob, AL, __, 0), E(0xA3, any, all, mov, moves, Ov, rAX, __, 0),
    E(0xA4, any, all, movsb, strings, Yb, Xb, __, repeats), E(0xA5, any, all, movsw, strings, Yv, Xv, __, repeats | by_size),
    E(0xA6, any, all, cmpsb, strings, Xb, Yb, __, repeats), E(0xA7, any, all, cmpsw, strings, Xv, Yv, __, repeats | by_size),
    E(0xA8, any, all, test, arithmetic, AL, Isb, __, 0), E(0xA9, any, all, test, arithmetic, rAX, Iz, __, 0),
    E(0xAA, any, all, stosb, strings, Yb, AL, __, repeats), E(0xAB, any, all, stosw, strings, Yv, rAX, __, repeats | by_size),
    E(0xAC, any, all, lodsb, strings, AL, Xb, __, repeats), E(0xAD, any, all, lodsw, strings, rAX, Xv, __, repeats | by_size),
    E(0xAE, any, all, scasb, strings, AL, Yb, __, repeats), E(0xAF, any, all, scasw, strings, rAX, Yv, __, repeats | by_size),
#define X(o) E(o, any, all, mov, moves, Zb, Isb, __, 0),
    EIGHT(X, 0xB0)
#undef X
#define X(o) E(o, any, all, mov, moves, Zv, Iv, __, 0),
    EIGHT(X, 0xB8)
#undef X
    GROUP2(0xC0, Eb, Ib), GROUP2(0xC1, Ev, Ib),
    E(0xC2, any, all, ret, control, Iw, __, __, f64), E(0xC3, any, all, ret, control, __, __, __, f64),
    E(0xC4, any, mem, les, moves, Gv, Mp, __, only32), E(0xC5, any, mem, lds, moves, Gv, Mp, __, only32),  // else VEX
    E(0xC6, any, n(0), mov, moves, Eb, Isb, __, 0), E(0xC7, any, n(0), mov, moves, Ev, Iz, __, 0),
    E(0xC8, any, all, enter, control, Iw, Ib, __, d64), E(0xC9, any, all, leave, control, __, __, __, d64),
    E(0xCA, any, all, retf, system, Iw, __, __, 0), E(0xCB, any, all, retf, system, __, __, __, 0),
    E(0xCC, any, all, int3, misc, __, __, __, 0), E(0xCD, any, all, int, misc, Ib, __, __, 0),
    E(0xCE, any, all, into, control, __, __, __, only32), E(0xCF, any, all, iretw, system, __, __, __, by_size),
    GROUP2(0xD0, Eb, one), GROUP2(0xD1, Ev, one), GROUP2(0xD2, Eb, CL), GROUP2(0xD3, Ev, CL),
    E(0xD4, any, all, aam, arithmetic, Ib, __, __, only32), E(0xD5, any, all, aad, arithmetic, Ib, __, __, only32),
    E(0xD6, any, all, salc, arithmetic, __, __, __, only32 | of_byte), E(0xD7, any, all, xlatb, misc, __, __, __, 0),
    E(0xE0, any, all, loopne, control, Jb, __, __, f64), E(0xE1, any, all, loope, control, Jb, __, __, f64),
    E(0xE2, any, all, loop, control, Jb, __, __, f64), E(0xE3, any, all, jcxz, control, Jb, __, __, f64 | by_address),
    E(0xE4, any, all, in, misc, AL, Ib, __, 0), E(0xE5, any, all, in, misc, eAX, Ib, __, max32),
    E(0xE6, any, all, out, misc, Ib, AL, __, 0), E(0xE7, any, all, out, misc, Ib, eAX, __, max32),
    E(0xE8, any, all, call, control, Jz, __, __, f64), E(0xE9, any, all, jmp, control, Jz, __, __, f64),
    E(0xEA, any, all, jmpf, system, Ap, __, __, only32), E(0xEB, any, all, jmp, control, Jb, __, __, f64),
    E(0xEC, any, all, in, misc, AL, DX, __, 0), E(0xED, any, all, in, misc, eAX, DX, __, max32),
    E(0xEE, any, all, out, misc, DX, AL, __, 0), E(0xEF, any, all, out, misc, DX, eAX, __, max32),
    E(0xF1, any, all, int1, misc, __, __, __, 0), E(0xF4, any, all, hlt, misc, __, __, __, 0),
    E(0xF5, any, all, cmc, arithmetic, __, __, __, 0),
    GROUP3(0xF6, Eb, Isb), GROUP3(0xF7, Ev, Iz),
    E(0xF8, any, all, clc, arithmetic, __, __, __, 0), E(0xF9, any, all, stc, arithmetic, __, __, __, 0),
    E(0xFA, any, all, cli, misc, __, __, __, 0), E(0xFB, any, all, sti, misc, __, __, __, 0),
    E(0xFC, any, all, cld, strings, __, __, __, 0), E(0xFD, any, all, std, strings, __, __, __, 0),
    E(0xFE, any, n(0), inc, arithmetic, Eb, __, __, lockable), E(0xFE, any, n(1), dec, arithmetic, Eb, __, __, lockable),
    E(0xFF, any, n(0), inc, arithmetic, Ev, __, __, lockable), E(0xFF, any, n(1), dec, arithmetic, Ev, __, __, lockable),
    E(0xFF, any, n(2), call, control, Ev, __, __, f64), E(0xFF, any, mem_n(3), callf, system, Mp, __, __, 0),
    E(0xFF, any, n(4), jmp, control, Ev, __, __, f64), E(0xFF, any, mem_n(5), jmpf, system, Mp, __, __, 0),
    E(0xFF, any, n(6), push, moves, Ev, __, __, d64),
};

// The four columns of an SSE instruction: ps, pd, ss, sd
#define FOUR(o, name, family, imm) \
    E(o, np, all, name##ps, family, V, W, imm, 0), E(o, p66, all, name##pd, family, V, W, imm, 0), \
    E(o, pF3, all, name##ss, family, V, Wd, imm, 0), E(o, pF2, all, name##sd, family, V, Wq, imm, 0)
#define PACKED(o, name, family, imm) \
    E(o, np, all, name##ps, family, V, W, imm, 0), E(o, p66, all, name##pd, family, V, W, imm, 0)
// An MMX instruction and the same on XMM registers
#define BOTH(o, name, family) E(o, np, all, name, mmx, Pq, Qq, __, 0), E(o, p66, all, name, family, V, W, __, 0)
#define LOW(o, name) E(o, np, all, name, mmx, Pq, Qd, __, 0), E(o, p66, all, name, sse_int, V, W, __, 0)
#define SHIFT(o, digit, name) \
    E(o, np, reg_n(digit), name, mmx, Nq, Ib, __, 0), E(o, p66, reg_n(digit), name, sse_int, U, Ib, __, 0)

// Tables A-3, A-6. A line with `np` is one the manual marks NP on the instruction's own page, or, for a register form
// of 0F 01 and the like, one whose neighbours with a prefix are other instructions.
constexpr entry two_byte[] = {
    E(0x00, any, n(0), sldt, system, RvMw, __, __, 0), E(0x00, any, n(1), str, system, RvMw, __, __, 0),
    E(0x00, any, n(2), lldt, system, Ew, __, __, 0), E(0x00, any, n(3), ltr, system, Ew, __, __, 0),
    E(0x00, any, n(4), verr, system, Ew, __, __, 0), E(0x00, any, n(5), verw, system, Ew, __, __, 0),
    E(0x01, any, mem_n(0), sgdt, system, Ms, __, __, 0), E(0x01, any, mem_n(1), sidt, system, Ms, __, __, 0),
    E(0x01, any, mem_n(2), lgdt, system, Ms, __, __, 0), E(0x01, any, mem_n(3), lidt, system, Ms, __, __, 0),
    E(0x01, any, n(4), smsw, system, RvMw, __, __, 0), E(0x01, any, n(6), lmsw, system, Ew, __, __, 0),
    E(0x01, any, mem_n(7), invlpg, system, M0, __, __, 0), E(0x01, any, is(0xF8), swapgs, system, __, __, __, only64),
    E(0x01, any, is(0xF9), rdtscp, misc, __, __, __, 0),
    E(0x02, any, all, lar, system, Gv, Ew, __, 0), E(0x03, any, all, lsl, system, Gv, Ew, __, 0),
    E(0x05, any, all, syscall, misc, __, __, __, only64), E(0x06, any, all, clts, system, __, __, __, 0),
    E(0x07, any, all, sysret, system, __, __, __, only64),
    E(0x08, any, all, invd, system, __, __, __, 0), E(0x09, any, all, wbinvd, system, __, __, __, 0),
    E(0x0B, any, all, ud2, misc, __, __, __, 0), E(0x0D, any, mem_n(1), prefetchw, misc, Mb, __, __, 0),
    E(0x10, np, all, movups, sse_int, V, W, __, 0), E(0x10, p66, all, movupd, sse_int, V, W, __, 0),
    E(0x10, pF3, all, movss, sse_int, V, Wd, __, 0), E(0x10, pF2, all, movsd, sse_int, V, Wq, __, 0),
    E(0x11, np, all, movups, sse_int, W, V, __, 0), E(0x11, p66, all, movupd, sse_int, W, V, __, 0),
    E(0x11, pF3, all, movss, sse_int, Wd, V, __, 0), E(0x11, pF2, all, movsd, sse_int, Wq, V, __, 0),
    E(0x12, np, mem, movlps, sse_int, V, Mq, __, 0), E(0x12, np, reg, movhlps, sse_int, V, U, __, 0),
    E(0x12, p66, mem, movlpd, sse_int, V, Mq, __, 0), E(0x12, pF3, all, movsldup, sse3, V, W, __, 0),
    E(0x12, pF2, all, movddup, sse3, V, Wq, __, 0),
    E(0x13, np, mem, movlps, sse_int, Mq, V, __, 0), E(0x13, p66, mem, movlpd, sse_int, Mq, V, __, 0),
    PACKED(0x14, unpckl, sse_int, __), PACKED(0x15, unpckh, sse_int, __),
    E(0x16, np, mem, movhps, sse_int, V, Mq, __, 0), E(0x16, np, reg, movlhps, sse_int, V, U, __, 0),
    E(0x16, p66, mem, movhpd, sse_int, V, Mq, __, 0), E(0x16, pF3, all, movshdup, sse3, V, W, __, 0),
    E(0x17, np, mem, movhps, sse_int, Mq, V, __, 0), E(0x17, p66, mem, movhpd, sse_int, Mq, V, __, 0),
    E(0x18, any, mem_n(0), prefetchnta, misc, Mb, __, __, 0), E(0x18, any, mem_n(1), prefetcht0, misc, Mb, __, __, 0),
    E(0x18, any, mem_n(2), prefetcht1, misc, Mb, __, __, 0), E(0x18, any, mem_n(3), prefetcht2, misc, Mb, __, __, 0),
    // "Reserved-NOP" of the map, 0F 18 to 0F 1F; later processors gave some of them a meaning
    E(0x18, any, all, nop, misc, Ev, __, __, 0), E(0x19, any, all, nop, misc, Ev, __, __, 0),
    E(0x1A, any, all, nop, misc, Ev, __, __, 0), E(0x1B, any, all, nop, misc, Ev, __, __, 0),
    E(0x1C, any, all, nop, misc, Ev, __, __, 0), E(0x1D, any, all, nop, misc, Ev, __, __, 0),
    E(0x1E, pF3, is(0xFA), endbr64, misc, __, __, __, 0), E(0x1E, pF3, is(0xFB), endbr32, misc, __, __, __, 0),
    E(0x1E, any, all, nop, misc, Ev, __, __, 0), E(0x1F, any, all, nop, misc, Ev, __, __, 0),
    E(0x20, any, all, mov, system, Rn, Cn, __, no_mod), E(0x21, any, all, mov, system, Rn, Dn, __, no_mod),
    E(0x22, any, all, mov, system, Cn, Rn, __, no_mod), E(0x23, any, all, mov, system, Dn, Rn, __, no_mod),
    PACKED(0x28, mova, sse_int, __),
    E(0x29, np, all, movaps, sse_int, W, V, __, 0), E(0x29, p66, all, movapd, sse_int, W, V, __, 0),
    E(0x2A, np, all, cvtpi2ps, mmx, V, Qq, __, 0), E(0x2A, p66, all, cvtpi2pd, mmx, V, Qq, __, 0),
    E(0x2A, pF3, all, cvtsi2ss, sse_cvt, V, Ey, __, 0), E(0x2A, pF2, all, cvtsi2sd, sse_cvt, V, Ey, __, 0),
    E(0x2B, np, mem, movntps, sse_int, Mdq, V, __, 0), E(0x2B, p66, mem, movntpd, sse_int, Mdq, V, __, 0),
    E(0x2C, np, all, cvttps2pi, mmx, Pq, Wq, __, 0), E(0x2C, p66, all, cvttpd2pi, mmx, Pq, W, __, 0),
    E(0x2C, pF3, all, cvttss2si, sse_cvt, Gy, Wd, __, 0), E(0x2C, pF2, all, cvttsd2si, sse_cvt, Gy, Wq, __, 0),
    E(0x2D, np, all, cvtps2pi, mmx, Pq, Wq, __, 0), E(0x2D, p66, all, cvtpd2pi, mmx, Pq, W, __, 0),
    E(0x2D, pF3, all, cvtss2si, sse_cvt, Gy, Wd, __, 0), E(0x2D, pF2, all, cvtsd2si, sse_cvt, Gy, Wq, __, 0),
    E(0x2E, np, all, ucomiss, sse_fp, V, Wd, __, 0), E(0x2E, p66, all, ucomisd, sse_fp, V, Wq, __, 0),
    E(0x2F, np, all, comiss, sse_fp, V, Wd, __, 0), E(0x2F, p66, all, comisd, sse_fp, V, Wq, __, 0),
    E(0x30, any, all, wrmsr, system, __, __, __, 0), E(0x31, any, all, rdtsc, misc, __, __, __, 0),
    E(0x32, any, all, rdmsr, system, __, __, __, 0), E(0x33, any, all, rdpmc, misc, __, __, __, 0),
    E(0x34, any, all, sysenter, system, __, __, __, 0), E(0x35, any, all, sysexit, system, __, __, __, 0),
#define X(c, name) E(0x40 + c, any, all, cmov##name, moves, Gv, Ev, __, 0),
    CONDITIONS(X)
#undef X
    E(0x50, np, reg, movmskps, sse_int, Gd, U, __, 0), E(0x50, p66, reg, movmskpd, sse_int, Gd, U, __, 0),
    FOUR(0x51, sqrt, sse_fp, __),
    E(0x52, np, all, rsqrtps, sse_fp, V, W, __, 0), E(0x52, pF3, all, rsqrtss, sse_fp, V, Wd, __, 0),
    E(0x53, np, all, rcpps, sse_fp, V, W, __, 0), E(0x53, pF3, all, rcpss, sse_fp, V, Wd, __, 0),
    PACKED(0x54, and, sse_int, __), PACKED(0x55, andn, sse_int, __), PACKED(0x56, or, sse_int, __), PACKED(0x57, xor, sse_int, __),
    FOUR(0x58, add, sse_fp, __), FOUR(0x59, mul, sse_fp, __),
    E(0x5A, np, all, cvtps2pd, sse_cvt, V, Wq, __, 0), E(0x5A, p66, all, cvtpd2ps, sse_cvt, V, W, __, 0),
    E(0x5A, pF3, all, cvtss2sd, sse_cvt, V, Wd, __, 0), E(0x5A, pF2, all, cvtsd2ss, sse_cvt, V, Wq, __, 0),
    E(0x5B, np, all, cvtdq2ps, sse_cvt, V, W, __, 0), E(0x5B, p66, all, cvtps2dq, sse_cvt, V, W, __, 0),
    E(0x5B, pF3, all, cvttps2dq, sse_cvt, V, W, __, 0),
    FOUR(0x5C, sub, sse_fp, __), FOUR(0x5D, min, sse_fp, __), FOUR(0x5E, div, sse_fp, __), FOUR(0x5F, max, sse_fp, __),
    LOW(0x60, punpcklbw), LOW(0x61, punpcklwd), LOW(0x62, punpckldq),
    BOTH(0x63, packsswb, sse_int), BOTH(0x64, pcmpgtb, sse_int), BOTH(0x65, pcmpgtw, sse_int), BOTH(0x66, pcmpgtd, sse_int),
    BOTH(0x67, packuswb, sse_int), BOTH(0x68, punpckhbw, sse_int), BOTH(0x69, punpckhwd, sse_int),
    BOTH(0x6A, punpckhdq, sse_int), BOTH(0x6B, packssdw, sse_int),
    E(0x6C, p66, all, punpcklqdq, sse_int, V, W, __, 0), E(0x6D, p66, all, punpckhqdq, sse_int, V, W, __, 0),
    E(0x6E, np, all, movd, mmx, Pq, Ey, __, by_w), E(0x6E, p66, all, movd, sse_int, V, Ey, __, by_w),
    E(0x6F, np, all, movq, mmx, Pq, Qq, __, 0), E(0x6F, p66, all, movdqa, sse_int, V, W, __, 0),
    E(0x6F, pF3, all, movdqu, sse_int, V, W, __, 0),
    E(0x70, np, all, pshufw, mmx, Pq, Qq, Ib, 0), E(0x70, p66, all, pshufd, sse_int, V, W, Ib, 0),
    E(0x70, pF3, all, pshufhw, sse_int, V, W, Ib, 0), E(0x70, pF2, all, pshuflw, sse_int, V, W, Ib, 0),
    SHIFT(0x71, 2, psrlw), SHIFT(0x71, 4, psraw), SHIFT(0x71, 6, psllw),
    SHIFT(0x72, 2, psrld), SHIFT(0x72, 4, psrad), SHIFT(0x72, 6, pslld),
    SHIFT(0x73, 2, psrlq), SHIFT(0x73, 6, psllq),
    E(0x73, p66, reg_n(3), psrldq, sse_int, U, Ib, __, 0), E(0x73, p66, reg_n(7), pslldq, sse_int, U, Ib, __, 0),
    BOTH(0x74, pcmpeqb, sse_int), BOTH(0x75, pcmpeqw, sse_int), BOTH(0x76, pcmpeqd, sse_int),
    E(0x77, np, all, emms, mmx, __, __, __, 0),
    E(0x7C, p66, all, haddpd, sse3, V, W, __, 0), E(0x7C, pF2, all, haddps, sse3, V, W, __, 0),
    E(0x7D, p66, all, hsubpd, sse3, V, W, __, 0), E(0x7D, pF2, all, hsubps, sse3, V, W, __, 0),
    E(0x7E, np, all, movd, mmx, Ey, Pq, __, by_w), E(0x7E, p66, all, movd, sse_int, Ey, V, __, by_w),
    E(0x7E, pF3, all, movq, sse_int, V, Wq, __, 0),
    E(0x7F, np, all, movq, mmx, Qq, Pq, __, 0), E(0x7F, p66, all, movdqa, sse_int, W, V, __, 0),
    E(0x7F, pF3, all, movdqu, sse_int, W, V, __, 0),
#define X(c, name) E(0x80 + c, any, all, j##name, control, Jz, __, __, f64),
    CONDITIONS(X)
#undef X
#define X(c, name) E(0x90 + c, any, all, set##name, moves, Eb, __, __, 0),
    CONDITIONS(X)
#undef X
    E(0xA0, any, all, push, system, FS, __, __, d64), E(0xA1, any, all, pop, system, FS, __, __, d64),
    E(0xA2, any, all, cpuid, misc, __, __, __, 0), E(0xA3, any, all, bt, shifts, Ev, Gv, __, 0),
    E(0xA4, any, all, shld, shifts, Ev, Gv, Ib, 0), E(0xA5, any, all, shld, shifts, Ev, Gv, CL, 0),
    E(0xA8, any, all, push, system, GS, __, __, d64), E(0xA9, any, all, pop, system, GS, __, __, d64),
    E(0xAB, any, all, bts, shifts, Ev, Gv, __, lockable),
    E(0xAC, any, all, shrd, shifts, Ev, Gv, Ib, 0), E(0xAD, any, all, shrd, shifts, Ev, Gv, CL, 0),
    E(0xAE, np, mem_n(0), fxsave, misc, Mx, __, __, by_w), E(0xAE, np, mem_n(1), fxrstor, misc, Mx, __, __, by_w),
    E(0xAE, np, mem_n(2), ldmxcsr, sse_fp, Md, __, __, 0), E(0xAE, np, mem_n(3), stmxcsr, sse_fp, Md, __, __, 0),
    E(0xAE, np, mem_n(7), clflush, misc, Mb, __, __, 0),
    // the r/m field is ignored: SDM pp. 1256, 1304, 1917
    E(0xAE, np, reg_n(5), lfence, atomics, __, __, __, 0), E(0xAE, np, reg_n(6), mfence, atomics, __, __, __, 0),
    E(0xAE, np, reg_n(7), sfence, atomics, __, __, __, 0),
    E(0xAF, any, all, imul, muldiv, Gv, Ev, __, 0),
    E(0xB0, any, all, cmpxchg, atomics, Eb, Gb, __, lockable), E(0xB1, any, all, cmpxchg, atomics, Ev, Gv, __, lockable),
    E(0xB2, any, mem, lss, system, Gv, Mp, __, 0), E(0xB3, any, all, btr, shifts, Ev, Gv, __, lockable),
    E(0xB4, any, mem, lfs, system, Gv, Mp, __, 0), E(0xB5, any, mem, lgs, system, Gv, Mp, __, 0),
    E(0xB6, any, all, movzx, moves, Gv, Eb, __, 0), E(0xB7, any, all, movzx, moves, Gv, Ew, __, 0),
    E(0xB8, pF3, all, popcnt, shifts, Gv, Ev, __, 0),
    E(0xBA, any, n(4), bt, shifts, Ev, Ib, __, 0), E(0xBA, any, n(5), bts, shifts, Ev, Ib, __, lockable),
    E(0xBA, any, n(6), btr, shifts, Ev, Ib, __, lockable), E(0xBA, any, n(7), btc, shifts, Ev, Ib, __, lockable),
    E(0xBB, any, all, btc, shifts, Ev, Gv, __, lockable),
    E(0xBC, any, all, bsf, shifts, Gv, Ev, __, 0), E(0xBD, any, all, bsr, shifts, Gv, Ev, __, 0),   // with F3 too: no tzcnt, lzcnt
    E(0xBE, any, all, movsx, moves, Gv, Eb, __, 0), E(0xBF, any, all, movsx, moves, Gv, Ew, __, 0),
    E(0xC0, any, all, xadd, atomics, Eb, Gb, __, lockable), E(0xC1, any, all, xadd, atomics, Ev, Gv, __, lockable),
    FOUR(0xC2, cmp, sse_fp, Ib),
    E(0xC3, np, mem, movnti, sse_int, My, Gy, __, 0),
    E(0xC4, np, all, pinsrw, mmx, Pq, RdMw, Ib, 0), E(0xC4, p66, all, pinsrw, sse_int, V, RdMw, Ib, 0),
    E(0xC5, np, reg, pextrw, mmx, Gd, Nq, Ib, 0), E(0xC5, p66, reg, pextrw, sse_int, Gd, U, Ib, 0),
    PACKED(0xC6, shuf, sse_int, Ib),
    E(0xC7, any, mem_n(1), cmpxchg8b, atomics, Myy, __, __, by_w | lockable),
#define X(o) E(o, any, all, bswap, moves, Zv, __, __, 0),
    EIGHT(X, 0xC8)
#undef X
    E(0xD0, p66, all, addsubpd, sse3, V, W, __, 0), E(0xD0, pF2, all, addsubps, sse3, V, W, __, 0),
    BOTH(0xD1, psrlw, sse_int), BOTH(0xD2, psrld, sse_int), BOTH(0xD3, psrlq, sse_int), BOTH(0xD4, paddq, sse_int),
    BOTH(0xD5, pmullw, sse_int),
    E(0xD6, p66, all, movq, sse_int, Wq, V, __, 0), E(0xD6, pF3, reg, movq2dq, mmx, V, Nq, __, 0),
    E(0xD6, pF2, reg, movdq2q, mmx, Pq, U, __, 0),
    E(0xD7, np, reg, pmovmskb, mmx, Gd, Nq, __, 0), E(0xD7, p66, reg, pmovmskb, sse_int, Gd, U, __, 0),
    BOTH(0xD8, psubusb, sse_int), BOTH(0xD9, psubusw, sse_int), BOTH(0xDA, pminub, sse_int), BOTH(0xDB, pand, sse_int),
    BOTH(0xDC, paddusb, sse_int), BOTH(0xDD, paddusw, sse_int), BOTH(0xDE, pmaxub, sse_int), BOTH(0xDF, pandn, sse_int),
    BOTH(0xE0, pavgb, sse_int), BOTH(0xE1, psraw, sse_int), BOTH(0xE2, psrad, sse_int), BOTH(0xE3, pavgw, sse_int),
    BOTH(0xE4, pmulhuw, sse_int), BOTH(0xE5, pmulhw, sse_int),
    E(0xE6, p66, all, cvttpd2dq, sse_cvt, V, W, __, 0), E(0xE6, pF3, all, cvtdq2pd, sse_cvt, V, Wq, __, 0),
    E(0xE6, pF2, all, cvtpd2dq, sse_cvt, V, W, __, 0),
    E(0xE7, np, mem, movntq, mmx, Mq, Pq, __, 0), E(0xE7, p66, mem, movntdq, sse_int, Mdq, V, __, 0),
    BOTH(0xE8, psubsb, sse_int), BOTH(0xE9, psubsw, sse_int), BOTH(0xEA, pminsw, sse_int), BOTH(0xEB, por, sse_int),
    BOTH(0xEC, paddsb, sse_int), BOTH(0xED, paddsw, sse_int), BOTH(0xEE, pmaxsw, sse_int), BOTH(0xEF, pxor, sse_int),
    E(0xF0, pF2, mem, lddqu, sse3, V, Mdq, __, 0),
    BOTH(0xF1, psllw, sse_int), BOTH(0xF2, pslld, sse_int), BOTH(0xF3, psllq, sse_int), BOTH(0xF4, pmuludq, sse_int),
    BOTH(0xF5, pmaddwd, sse_int), BOTH(0xF6, psadbw, sse_int),
    E(0xF7, np, reg, maskmovq, mmx, Pq, Nq, __, 0), E(0xF7, p66, reg, maskmovdqu, sse_int, V, U, __, 0),
    BOTH(0xF8, psubb, sse_int), BOTH(0xF9, psubw, sse_int), BOTH(0xFA, psubd, sse_int), BOTH(0xFB, psubq, sse_int),
    BOTH(0xFC, paddb, sse_int), BOTH(0xFD, paddw, sse_int), BOTH(0xFE, paddd, sse_int),
};

// Table A-4
#define SSE4(o, name, from) E(o, p66, all, name, sse4, V, from, __, 0)
constexpr entry three_38[] = {
    BOTH(0x00, pshufb, sse3), BOTH(0x01, phaddw, sse3), BOTH(0x02, phaddd, sse3), BOTH(0x03, phaddsw, sse3),
    BOTH(0x04, pmaddubsw, sse3), BOTH(0x05, phsubw, sse3), BOTH(0x06, phsubd, sse3), BOTH(0x07, phsubsw, sse3),
    BOTH(0x08, psignb, sse3), BOTH(0x09, psignw, sse3), BOTH(0x0A, psignd, sse3), BOTH(0x0B, pmulhrsw, sse3),
    E(0x10, p66, all, pblendvb, sse4, V, W, XMM0, 0), E(0x14, p66, all, blendvps, sse4, V, W, XMM0, 0),
    E(0x15, p66, all, blendvpd, sse4, V, W, XMM0, 0), SSE4(0x17, ptest, W),
    BOTH(0x1C, pabsb, sse3), BOTH(0x1D, pabsw, sse3), BOTH(0x1E, pabsd, sse3),
    SSE4(0x20, pmovsxbw, Wq), SSE4(0x21, pmovsxbd, Wd), SSE4(0x22, pmovsxbq, Ww), SSE4(0x23, pmovsxwd, Wq),
    SSE4(0x24, pmovsxwq, Wd), SSE4(0x25, pmovsxdq, Wq), SSE4(0x28, pmuldq, W), SSE4(0x29, pcmpeqq, W),
    E(0x2A, p66, mem, movntdqa, sse4, V, Mdq, __, 0), SSE4(0x2B, packusdw, W),
    SSE4(0x30, pmovzxbw, Wq), SSE4(0x31, pmovzxbd, Wd), SSE4(0x32, pmovzxbq, Ww), SSE4(0x33, pmovzxwd, Wq),
    SSE4(0x34, pmovzxwq, Wd), SSE4(0x35, pmovzxdq, Wq), SSE4(0x37, pcmpgtq, W), SSE4(0x38, pminsb, W), SSE4(0x39, pminsd, W),
    SSE4(0x3A, pminuw, W), SSE4(0x3B, pminud, W), SSE4(0x3C, pmaxsb, W), SSE4(0x3D, pmaxsd, W), SSE4(0x3E, pmaxuw, W),
    SSE4(0x3F, pmaxud, W), SSE4(0x40, pmulld, W), SSE4(0x41, phminposuw, W),
    E(0xF0, pF2, all, crc32, sse4, Gy, Eb, __, 0), E(0xF1, pF2, all, crc32, sse4, Gy, Ev, __, 0),
};

// Table A-5
#define SSE4I(o, name, from) E(o, p66, all, name, sse4, V, from, Ib, 0)
constexpr entry three_3A[] = {
    SSE4I(0x08, roundps, W), SSE4I(0x09, roundpd, W), SSE4I(0x0A, roundss, Wd), SSE4I(0x0B, roundsd, Wq), SSE4I(0x0C, blendps, W),
    SSE4I(0x0D, blendpd, W), SSE4I(0x0E, pblendw, W),
    E(0x0F, np, all, palignr, mmx, Pq, Qq, Ib, 0), E(0x0F, p66, all, palignr, sse3, V, W, Ib, 0),
    E(0x14, p66, all, pextrb, sse4, RdMb, V, Ib, 0), E(0x15, p66, all, pextrw, sse4, RdMw, V, Ib, 0),
    E(0x16, p66, all, pextrd, sse4, Ey, V, Ib, by_w), E(0x17, p66, all, extractps, sse4, Ed, V, Ib, 0),
    E(0x20, p66, all, pinsrb, sse4, V, RdMb, Ib, 0), SSE4I(0x21, insertps, Wd),
    E(0x22, p66, all, pinsrd, sse4, V, Ey, Ib, by_w),
    SSE4I(0x40, dpps, W), SSE4I(0x41, dppd, W), SSE4I(0x42, mpsadbw, W),
    SSE4I(0x60, pcmpestrm, W), SSE4I(0x61, pcmpestri, W), SSE4I(0x62, pcmpistrm, W), SSE4I(0x63, pcmpistri, W),
};

// Tables A-7 to A-22: by the escape byte and the whole ModR/M byte
#define F1(o, x, name, a) E(o, any, x, name, x87, a, __, __, 0)
#define F2(o, x, name, a, b) E(o, any, x, name, x87, a, b, __, 0)
#define F0(o, x, name) E(o, any, is(x), name, x87, __, __, __, 0)
#define FT(o, x, name) E(o, any, is(x), name, x87_trans, __, __, __, 0)
#define FARITHMETIC(o, i, size) \
    F1(o, mem_n(0), f##i##add, size), F1(o, mem_n(1), f##i##mul, size), F1(o, mem_n(2), f##i##com, size), \
    F1(o, mem_n(3), f##i##comp, size), F1(o, mem_n(4), f##i##sub, size), F1(o, mem_n(5), f##i##subr, size), \
    F1(o, mem_n(6), f##i##div, size), F1(o, mem_n(7), f##i##divr, size)
constexpr entry x87_map[] = {
    FARITHMETIC(0xD8, , Md),
    F2(0xD8, reg_n(0), fadd, ST, STi), F2(0xD8, reg_n(1), fmul, ST, STi), F1(0xD8, reg_n(2), fcom, STi), F1(0xD8, reg_n(3), fcomp, STi),
    F2(0xD8, reg_n(4), fsub, ST, STi), F2(0xD8, reg_n(5), fsubr, ST, STi), F2(0xD8, reg_n(6), fdiv, ST, STi),
    F2(0xD8, reg_n(7), fdivr, ST, STi),
    F1(0xD9, mem_n(0), fld, Md), F1(0xD9, mem_n(2), fst, Md), F1(0xD9, mem_n(3), fstp, Md), F1(0xD9, mem_n(4), fldenv, Menv),
    F1(0xD9, mem_n(5), fldcw, Mw), F1(0xD9, mem_n(6), fnstenv, Menv), F1(0xD9, mem_n(7), fnstcw, Mw),
    F1(0xD9, reg_n(0), fld, STi), F1(0xD9, reg_n(1), fxch, STi), F0(0xD9, 0xD0, fnop), F0(0xD9, 0xE0, fchs), F0(0xD9, 0xE1, fabs),
    F0(0xD9, 0xE4, ftst), F0(0xD9, 0xE5, fxam), F0(0xD9, 0xE8, fld1), F0(0xD9, 0xE9, fldl2t), F0(0xD9, 0xEA, fldl2e),
    F0(0xD9, 0xEB, fldpi), F0(0xD9, 0xEC, fldlg2), F0(0xD9, 0xED, fldln2), F0(0xD9, 0xEE, fldz),
    FT(0xD9, 0xF0, f2xm1), FT(0xD9, 0xF1, fyl2x), FT(0xD9, 0xF2, fptan), FT(0xD9, 0xF3, fpatan), F0(0xD9, 0xF4, fxtract),
    F0(0xD9, 0xF5, fprem1), F0(0xD9, 0xF6, fdecstp), F0(0xD9, 0xF7, fincstp), F0(0xD9, 0xF8, fprem), FT(0xD9, 0xF9, fyl2xp1),
    F0(0xD9, 0xFA, fsqrt), FT(0xD9, 0xFB, fsincos), F0(0xD9, 0xFC, frndint), F0(0xD9, 0xFD, fscale), FT(0xD9, 0xFE, fsin),
    FT(0xD9, 0xFF, fcos),
    FARITHMETIC(0xDA, i, Md),
    F2(0xDA, reg_n(0), fcmovb, ST, STi), F2(0xDA, reg_n(1), fcmove, ST, STi), F2(0xDA, reg_n(2), fcmovbe, ST, STi),
    F2(0xDA, reg_n(3), fcmovu, ST, STi), F0(0xDA, 0xE9, fucompp),
    F1(0xDB, mem_n(0), fild, Md), F1(0xDB, mem_n(1), fisttp, Md), F1(0xDB, mem_n(2), fist, Md), F1(0xDB, mem_n(3), fistp, Md),
    F1(0xDB, mem_n(5), fld, Mt), F1(0xDB, mem_n(7), fstp, Mt),
    F2(0xDB, reg_n(0), fcmovnb, ST, STi), F2(0xDB, reg_n(1), fcmovne, ST, STi), F2(0xDB, reg_n(2), fcmovnbe, ST, STi),
    F2(0xDB, reg_n(3), fcmovnu, ST, STi), F0(0xDB, 0xE2, fnclex), F0(0xDB, 0xE3, fninit), F2(0xDB, reg_n(5), fucomi, ST, STi),
    F2(0xDB, reg_n(6), fcomi, ST, STi),
    FARITHMETIC(0xDC, , Mq),
    F2(0xDC, reg_n(0), fadd, STi, ST), F2(0xDC, reg_n(1), fmul, STi, ST), F2(0xDC, reg_n(4), fsubr, STi, ST),
    F2(0xDC, reg_n(5), fsub, STi, ST), F2(0xDC, reg_n(6), fdivr, STi, ST), F2(0xDC, reg_n(7), fdiv, STi, ST),
    F1(0xDD, mem_n(0), fld, Mq), F1(0xDD, mem_n(1), fisttp, Mq), F1(0xDD, mem_n(2), fst, Mq), F1(0xDD, mem_n(3), fstp, Mq),
    F1(0xDD, mem_n(4), frstor, Msav), F1(0xDD, mem_n(6), fnsave, Msav), F1(0xDD, mem_n(7), fnstsw, Mw),
    F1(0xDD, reg_n(0), ffree, STi), F1(0xDD, reg_n(2), fst, STi), F1(0xDD, reg_n(3), fstp, STi), F1(0xDD, reg_n(4), fucom, STi),
    F1(0xDD, reg_n(5), fucomp, STi),
    FARITHMETIC(0xDE, i, Mw),
    F2(0xDE, reg_n(0), faddp, STi, ST), F2(0xDE, reg_n(1), fmulp, STi, ST), F0(0xDE, 0xD9, fcompp), F2(0xDE, reg_n(4), fsubrp, STi, ST),
    F2(0xDE, reg_n(5), fsubp, STi, ST), F2(0xDE, reg_n(6), fdivrp, STi, ST), F2(0xDE, reg_n(7), fdivp, STi, ST),
    F1(0xDF, reg_n(0), ffreep, STi),                       // a blank of Table A-22; QEMU 11.1.4 has it as ffree and a pop
    F1(0xDF, mem_n(0), fild, Mw), F1(0xDF, mem_n(1), fisttp, Mw), F1(0xDF, mem_n(2), fist, Mw), F1(0xDF, mem_n(3), fistp, Mw),
    F1(0xDF, mem_n(4), fbld, Mt), F1(0xDF, mem_n(5), fild, Mq), F1(0xDF, mem_n(6), fbstp, Mt), F1(0xDF, mem_n(7), fistp, Mq),
    F1(0xDF, is(0xE0), fnstsw, AX), F2(0xDF, reg_n(5), fucomip, ST, STi), F2(0xDF, reg_n(6), fcomip, ST, STi),
};

#undef E
#undef CONDITIONS
#undef ARITHMETIC
#undef GROUP1
#undef GROUP2
#undef GROUP3
#undef EIGHT
#undef FOUR
#undef PACKED
#undef BOTH
#undef LOW
#undef SHIFT
#undef SSE4
#undef SSE4I
#undef F0
#undef F1
#undef F2
#undef FT
#undef FARITHMETIC

}  // namespace p18::maps
