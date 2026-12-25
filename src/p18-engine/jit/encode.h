// The encoder: writes POWER8 instructions, one function for each form of forms.inc, named as the assembler names it (and_,
// or_, xor_ where C++ has the word; a last _ for the assembler's dot otherwise). It checks nothing but the room.
#pragma once
#include "insn.h"

namespace p18 {

// Where instructions go. A place is told by the number of its word from `base`.
struct code {
    u32 *base;
    u32 at, room;            // the next word, and how many there are
    bool little;             // the host is little-endian: what guest_load and guest_store of the maker ask
    bool full;               // a word had no room any more; what was written is of no use
    u32 literals;            // where the numbers begin that literal() has put at the end of the room
};

// Every instruction goes through here. A word is stored as the processor that runs this stores a number of 32 bits,
// which in either byte order is how it fetches an instruction.
inline void emit_word(code &c, u32 word) {
    if (c.at < c.literals)
        c.base[c.at++] = word;
    else
        c.full = true;
}

#define P18_REGISTERS(a, b, c) (u32{a} << 21 | u32{b} << 16 | u32{c} << 11)
#define P18_SHIFT6(h) ((u32(h) & 31) << 11 | (u32(h) >> 5 & 1) << 1)
#define P18_MASK6(m) ((u32(m) & 31) << 6 | (u32(m) >> 5 & 1) << 5)
#define T_A_I(n, w) inline void n(code &c, u32 t, u32 a, s64 i) { emit_word(c, w | P18_REGISTERS(t, a, 0) | (u32(i) & 0xFFFF)); }
#define A_S_I(n, w) inline void n(code &c, u32 a, u32 s, u32 i) { emit_word(c, w | P18_REGISTERS(s, a, 0) | (i & 0xFFFF)); }
#define T_D_A(n, w) inline void n(code &c, u32 t, s64 d, u32 a) { emit_word(c, w | P18_REGISTERS(t, a, 0) | (u32(d) & 0xFFFF)); }
#define T_DS_A(n, w) inline void n(code &c, u32 t, s64 d, u32 a) { emit_word(c, w | P18_REGISTERS(t, a, 0) | (u32(d) & 0xFFFC)); }
#define T_A_B(n, w) inline void n(code &c, u32 t, u32 a, u32 b) { emit_word(c, w | P18_REGISTERS(t, a, b)); }
#define T_A(n, w) inline void n(code &c, u32 t, u32 a) { emit_word(c, w | P18_REGISTERS(t, a, 0)); }
#define A_S_B(n, w) inline void n(code &c, u32 a, u32 s, u32 b) { emit_word(c, w | P18_REGISTERS(s, a, b)); }
#define A_S(n, w) inline void n(code &c, u32 a, u32 s) { emit_word(c, w | P18_REGISTERS(s, a, 0)); }
#define A_S_H(n, w) inline void n(code &c, u32 a, u32 s, u32 h) { emit_word(c, w | P18_REGISTERS(s, a, h)); }
#define A_S_H6(n, w) inline void n(code &c, u32 a, u32 s, u32 h) { emit_word(c, w | P18_REGISTERS(s, a, 0) | P18_SHIFT6(h)); }
#define A_S_H_B_E(n, w) \
    inline void n(code &c, u32 a, u32 s, u32 h, u32 b, u32 e) { emit_word(c, w | P18_REGISTERS(s, a, h) | b << 6 | e << 1); }
#define A_S_B_B_E(n, w) A_S_H_B_E(n, w)
#define A_S_H6_M(n, w) \
    inline void n(code &c, u32 a, u32 s, u32 h, u32 m) { emit_word(c, w | P18_REGISTERS(s, a, 0) | P18_SHIFT6(h) | P18_MASK6(m)); }
#define A_S_B_M(n, w) \
    inline void n(code &c, u32 a, u32 s, u32 b, u32 m) { emit_word(c, w | P18_REGISTERS(s, a, b) | P18_MASK6(m)); }
#define F_A_B(n, w) inline void n(code &c, u32 f, u32 a, u32 b) { emit_word(c, w | P18_REGISTERS(f << 2, a, b)); }
#define F_A_I(n, w) inline void n(code &c, u32 f, u32 a, s64 i) { emit_word(c, w | P18_REGISTERS(f << 2, a, 0) | (u32(i) & 0xFFFF)); }
#define F_A_U(n, w) F_A_I(n, w)
#define T_A_B_C(n, w) inline void n(code &c, u32 t, u32 a, u32 b, u32 bit) { emit_word(c, w | P18_REGISTERS(t, a, b) | bit << 6); }
#define C_C_C(n, w) T_A_B(n, w)
#define T_B(n, w) inline void n(code &c, u32 t, u32 b) { emit_word(c, w | P18_REGISTERS(t, 0, b)); }
#define T_B_N(n, w) inline void n(code &c, u32 t, u32 b, u32 lane) { emit_word(c, w | P18_REGISTERS(t, lane, b)); }
#define T_N(n, w) inline void n(code &c, u32 t, s64 i) { emit_word(c, w | P18_REGISTERS(t, u32(i) & 31, 0)); }
#define T_A_B_H(n, w) inline void n(code &c, u32 t, u32 a, u32 b, u32 h) { emit_word(c, w | P18_REGISTERS(t, a, b) | h << 8); }
#define ONE_T(n, w) inline void n(code &c, u32 t) { emit_word(c, w | t << 21); }
#define WHOLE(n, w) inline void n(code &c) { emit_word(c, w); }
#define P18_VSX(t, a, b) (P18_REGISTERS(t & 31, a & 31, b & 31) | (a >> 5) << 2 | (b >> 5) << 1 | t >> 5)
#define X_T_A_B(n, w) inline void n(code &c, u32 t, u32 a, u32 b) { emit_word(c, w | P18_VSX(t, a, b)); }
#define X_T_A_B_H(n, w) inline void n(code &c, u32 t, u32 a, u32 b, u32 h) { emit_word(c, w | P18_VSX(t, a, b) | h << 8); }
#define X_T_A_B_C(n, w) \
    inline void n(code &c, u32 t, u32 a, u32 b, u32 by) { emit_word(c, w | P18_VSX(t, a, b) | (by & 31) << 6 | (by >> 5) << 3); }
#define X_T_B(n, w) inline void n(code &c, u32 t, u32 b) { emit_word(c, w | P18_VSX(t, 0u, b)); }
#define X_T_B_N(n, w) inline void n(code &c, u32 t, u32 b, u32 lane) { emit_word(c, w | P18_VSX(t, lane, b)); }
#define X_F_A_B(n, w) inline void n(code &c, u32 f, u32 a, u32 b) { emit_word(c, w | P18_VSX(0u, a, b) | f << 23); }
#define X_F_B(n, w) inline void n(code &c, u32 f, u32 b) { emit_word(c, w | P18_VSX(0u, 0u, b) | f << 23); }
#define X_T_B_A(n, w) inline void n(code &c, u32 t, u32 a) { emit_word(c, w | P18_VSX(t, a, 0u)); }
#define X_A_T(n, w) inline void n(code &c, u32 a, u32 t) { emit_word(c, w | P18_VSX(t, a, 0u)); }
#include "forms.inc"
#undef T_A_I
#undef A_S_I
#undef T_D_A
#undef T_DS_A
#undef T_A_B
#undef T_A
#undef A_S_B
#undef A_S
#undef A_S_H
#undef A_S_H6
#undef A_S_H_B_E
#undef A_S_B_B_E
#undef A_S_H6_M
#undef A_S_B_M
#undef F_A_B
#undef F_A_I
#undef F_A_U
#undef T_A_B_C
#undef C_C_C
#undef T_B
#undef T_B_N
#undef T_N
#undef T_A_B_H
#undef ONE_T
#undef WHOLE
#undef X_T_A_B
#undef X_T_A_B_H
#undef X_T_A_B_C
#undef X_T_B
#undef X_T_B_N
#undef X_F_A_B
#undef X_F_B
#undef X_T_B_A
#undef X_A_T

// Branches, from word to word: b and bl reach 32 MB, bc 32 KB.
constexpr u32 branch_word(u32 from, u32 to, bool link) { return 0x48000000 | ((to - from) << 2 & 0x03FFFFFC) | (link ? 1 : 0); }
constexpr bool is_link(u32 word) { return word & 1; }
inline void b(code &c, u32 to) { emit_word(c, branch_word(c.at, to, false)); }
inline void bl(code &c, u32 to) { emit_word(c, branch_word(c.at, to, true)); }

// Taken when the bit of the condition register is as `when` says.
constexpr u32 condition_word(u32 from, u32 to, u32 bit, bool when) {
    return 0x40000000 | (when ? 12u : 4u) << 21 | bit << 16 | ((to - from) << 2 & 0xFFFC);
}
inline void bc(code &c, u32 bit, bool when, u32 to) { emit_word(c, condition_word(c.at, to, bit, when)); }
constexpr bool reaches(u32 from, u32 to) { return to - from + 8192 < 16384; }

// Forms with a name of their own in the assembler.
inline void li(code &c, u32 t, s64 i) { addi(c, t, 0, i); }
inline void lis(code &c, u32 t, s64 i) { addis(c, t, 0, i); }
inline void mr(code &c, u32 a, u32 s) { or_(c, a, s, s); }
inline void clear_above(code &c, u32 a, u32 s, u32 bits) { rldicl(c, a, s, 0, 64 - bits); }    // keeps the lowest bits
inline void sldi(code &c, u32 a, u32 s, u32 n) { rldicr(c, a, s, n, 63 - n); }
inline void srdi(code &c, u32 a, u32 s, u32 n) { rldicl(c, a, s, (64 - n) & 63, n); }

// Any number, in one to five instructions.
inline void constant(code &c, u32 t, u64 v) {
    const s64 s = s64(v);
    if (s == short(s)) {
        li(c, t, s);
        return;
    }
    const u32 low = u32(v);
    if (s == int(s)) {
        lis(c, t, s >> 16);
    } else if (v >> 31 == 1) {                         // 32 bits, the highest one set: lis would extend it
        li(c, t, 0);
        oris(c, t, t, low >> 16);
    } else {
        constant(c, t, u64(s >> 32));
        sldi(c, t, t, 32);
        if (low >> 16)
            oris(c, t, t, low >> 16);
    }
    if (low & 0xFFFF)
        ori(c, t, t, low & 0xFFFF);
}

// Numbers of 64 bits that code loads, at the end of the room; those that stand near the last ones are used again.
inline u64 literal(code &c, const u64 *v, u32 n) {
    auto *all = reinterpret_cast<u64 *>(c.base);
    const u32 end = c.room / 2, begin = c.literals / 2, last = end - begin < 256 ? end : begin + 256;
    for (u32 at = begin, k; at + n <= last; at++) {
        for (k = 0; k < n && all[at + k] == v[k];)
            k++;
        if (k == n)
            return u64(reinterpret_cast<__UINTPTR_TYPE__>(all + at));
    }
    if (c.full || c.at + 2 * n > c.literals) {
        c.full = true;
        return 0;
    }
    c.literals -= 2 * n;
    for (u32 k = 0; k < n; k++)
        all[c.literals / 2 + k] = v[k];
    return u64(reinterpret_cast<__UINTPTR_TYPE__>(c.base + c.literals));
}

}  // namespace p18
