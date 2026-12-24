// The numbers of the x87 for its routines (routines/x87.cpp, routines/x87_trans.cpp): what a routine is given and gives back,
// the first look at special operands, rounding and the exceptions. Page numbers are those of the PDF of Intel's combined
// manual, 325462.
//
// The host's floating-point unit is not used: its rounding is the guest's MXCSR's. A finite number that is not zero is
// worked on with bit 63 of its significand set, so that the exponent of a denormal number goes below 1. Rounding looks at
// 128 bits: the significand and the 64 bits after it, the last of which also stands for everything below.
//
// The order of the exceptions of one instruction is that of p. 113: a stack fault, an unsupported operand or an SNaN; a
// QNaN; another invalid operation or a divide by zero; a denormal operand; overflow and underflow; the inexact result.
#pragma once
#include "x87.h"
#include "routine.h"

#define RARE [[gnu::noinline, gnu::cold]]
#define LIKELY(x) __builtin_expect(!!(x), 1)

namespace p18 {

extern "C" [[gnu::const]] u64 p18_divide(u64 upper, u64 lower, u64 d);

namespace {

using u128 = unsigned __int128;
using s128 = __int128;

constexpr u64 top_bit = u64{1} << 63, no_exponent = 0x7FFF, no_sign = 0x8000, bias = 16383, wrapped = 24576;
constexpr u64 default_nan = 0xC000000000000000, default_nan_se = 0xFFFF;

struct number {
    u64 significand;
    s64 exponent;         // biased
    u64 sign;             // no_sign or 0
};

enum rounding : u64 { to_nearest, downward, upward, to_zero };
inline rounding rounding_of(u64 words) { return rounding(words >> 10 & 3); }

// How many bits at the end of a significand the precision setting leaves out (p. 216); 01 is reserved, and taken as 11.
inline u32 left_out(u64 words) {
    u64 pc = words >> 8 & 3;
    return pc == 0 ? 40 : pc == 2 ? 11 : 0;
}

// The status word after an instruction that found `flags`; C1 is the one in `flags`.
inline u64 status(u64 words, u64 flags, u64 cleared = x87_c1) {
    u64 s = (words >> in_status & 0xFFFF & ~cleared) | flags;
    return s | (s & ~words & 0x3F ? x87_es | x87_busy : 0);
}

inline u128 give(u64 significand, u64 se, u64 state) { return u128(se | state << out_status) << 64 | significand; }

// `barring`: those of the exceptions that keep the result from being stored when they are not masked
inline u128 give(u64 significand, u64 se, u64 words, u64 flags, u64 barring = x87_ie | x87_de | x87_ze, u64 cleared = x87_c1) {
    u64 stopped = flags & barring & ~words ? 1 : 0;
    return give(significand, se, status(words, flags, cleared) | stopped << (out_nothing - out_status));
}

inline bool faulted(u64 words) { return words >> in_underflow & 3; }

// A stack fault: p. 234; an empty register comes before a full one, p. 113
inline u64 fault_flags(u64 words) { return x87_ie | x87_sf | (words >> in_overflow & ~(words >> in_underflow) & 1 ? x87_c1 : 0); }
RARE inline u128 fault(u64 words) { return give(default_nan, default_nan_se, words, fault_flags(words)); }
RARE inline u128 invalid(u64 words) { return give(default_nan, default_nan_se, words, x87_ie); }

inline bool is_normal(u64 s, u64 se) { return (se & no_exponent) - 1 < 0x7FFE && s >> 63; }
inline bool is_zero(u64 s, u64 se) { return !(se & no_exponent) && !s; }
inline bool is_denormal(u64 s, u64 se) { return !(se & no_exponent) && s; }
inline bool is_unsupported(u64 s, u64 se) { return (se & no_exponent) && !(s >> 63); }        // p. 222
inline bool is_infinity(u64 s, u64 se) { return (se & no_exponent) == no_exponent && s == top_bit; }
inline bool is_nan(u64 s, u64 se) { return (se & no_exponent) == no_exponent && s > top_bit; }
inline bool is_signaling(u64 s, u64 se) { return is_nan(s, se) && !(s >> 62 & 1); }
inline u64 quiet(u64 s) { return s | u64{1} << 62; }

// of a finite number; 0 stays 0 with an exponent below all others
inline number normalized(u64 s, u64 se) {
    s64 e = se & no_exponent;
    if (LIKELY(e && s >> 63))
        return {s, e, se & no_sign};
    if (!s)
        return {0, -0x10000, se & no_sign};
    u32 by = __builtin_clzll(s);
    return {s << by, 1 - s64(by), se & no_sign};
}

struct wide {
    u64 upper, lower;
};

// moved right; what falls out leaves its mark in the last bit
inline wide moved_right(u64 upper, u64 lower, u64 by) {
    if (by == 0)
        return {upper, lower};
    if (by < 64)
        return {upper >> by, upper << (64 - by) | lower >> by | (lower << (64 - by) != 0)};
    if (by == 64)
        return {0, upper | (lower != 0)};
    if (by < 128)
        return {0, upper >> (by - 64) | (upper << (128 - by) != 0 || lower)};
    return {0, u64((upper | lower) != 0)};
}

// Whether the kept part grows, `rest` being what is cut off, as a fraction of 2^64 of the kept part's last place.
inline bool grows(rounding r, u64 sign, bool odd, u64 rest) {
    if (r == to_nearest)
        return rest > top_bit || (rest == top_bit && odd);
    return rest && r == (sign ? downward : upward);
}

struct rounded {
    u64 significand;      // 0: it grew to 2^64
    bool inexact, up;
};

inline rounded cut(u64 upper, u64 lower, u32 out, rounding r, u64 sign) {
    u64 unit = u64{1} << out, rest = out ? upper << (64 - out) | (lower != 0) : lower, kept = upper & (0 - unit);
    bool up = grows(r, sign, kept & unit, rest);
    return {kept + (up ? unit : 0), rest != 0, up};
}

// A result too large or too small for the format; `e` is the exponent before the rounding. Masked: p. 111 and 112, not
// masked: p. 237 and 238.
RARE inline u128 beyond(u64 words, u64 flags, u64 sign, s64 e, u64 upper, u64 lower, u32 out) {
    rounding r = rounding_of(words);
    rounded v = cut(upper, lower, out, r, sign);
    u64 found = (v.inexact ? x87_pe : 0) | (v.up ? x87_c1 : 0);
    s64 after = e;
    if (!v.significand)
        v.significand = top_bit, after++;
    if (after > 0x7FFE) {
        if (!(words & x87_oe)) {
            after -= wrapped;
            if (after > 0x7FFE)
                return give(top_bit, sign | no_exponent, words, flags | x87_oe | found);
            return give(v.significand, sign | after, words, flags | x87_oe | found);
        }
        if (r == to_nearest || r == (sign ? downward : upward))
            return give(top_bit, sign | no_exponent, words, flags | x87_oe | x87_pe | x87_c1);
        return give(~u64{0} << out, sign | 0x7FFE, words, flags | x87_oe | x87_pe);
    }
    if (after < 1 && !(words & x87_ue)) {
        after += wrapped;
        if (after < 1)
            return give(0, sign, words, flags | x87_ue | found);
        return give(v.significand, sign | after, words, flags | x87_ue | found);
    }
    if (e >= 1)
        return give(v.significand, sign | after, words, flags | found);
    // tiny and masked, or just below the smallest normal number and rounded up to it
    wide d = moved_right(upper, lower, 1 - e);
    v = cut(d.upper, d.lower, out, r, sign);
    flags |= (v.inexact ? x87_pe : 0) | (v.inexact && after < 1 ? x87_ue : 0) | (v.up ? x87_c1 : 0);
    return give(v.significand, sign | v.significand >> 63, words, flags);
}

// Rounds, packs and tells the exceptions. `upper` has bit 63 set.
inline u128 finish(u64 words, u64 flags, u64 sign, s64 e, u64 upper, u64 lower, u32 out) {
    rounded v = cut(upper, lower, out, rounding_of(words), sign);
    if (LIKELY(e >= 1 && e < 0x7FFE)) {
        s64 after = e + (v.significand == 0);
        return give(v.significand | (v.significand ? 0 : top_bit), sign | after, words,
                    flags | (v.inexact ? x87_pe : 0) | (v.up ? x87_c1 : 0));
    }
    return beyond(words, flags, sign, e, upper, lower, out);
}

// The first look at two operands of which one is not a normal number, or that a fault was found for: true when `out` is the
// result. NaNs: p. 107, the QNaN of an SNaN and a QNaN, else the larger significand.
RARE inline bool settled(u64 sa, u64 ea, u64 sb, u64 eb, u64 words, u128 *out) {
    if (faulted(words))
        return *out = fault(words), true;
    if (is_unsupported(sa, ea) || is_unsupported(sb, eb))
        return *out = invalid(words), true;
    bool na = is_nan(sa, ea), nb = is_nan(sb, eb);
    if (!na && !nb)
        return false;
    bool ga = is_signaling(sa, ea), gb = is_signaling(sb, eb), first = na;
    if (na && nb)
        first = ga != gb ? gb : sa != sb ? sa > sb : !(ea & no_sign);
    *out = give(quiet(first ? sa : sb), first ? ea : eb, words, ga || gb ? x87_ie : 0);
    return true;
}

inline u64 denormal_flag(u64 words, bool any) { return any || words >> in_denormal & 1 ? x87_de : 0; }
inline bool stops(u64 words, u64 flags) { return flags & ~words & x87_de; }
inline u128 stopped(u64 words) { return give(0, 0, words, x87_de); }

inline u128 infinity(u64 sign, u64 words, u64 flags) { return give(top_bit, sign | no_exponent, words, flags); }

// upper:lower / d, upper < d, without a call where lower is 0
inline u64 divided(u64 upper, u64 d) { return __builtin_divdeu(upper, d); }

}  // namespace

}  // namespace p18
