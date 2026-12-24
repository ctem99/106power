// The x87 in 80 bits, computed with integers. Page numbers are those of the PDF of Intel's combined manual, 325462.
//
// The host's floating-point unit is not used: its rounding is the guest's MXCSR's. A finite number that is not zero is
// worked on with bit 63 of its significand set, so that the exponent of a denormal number goes below 1. Rounding looks at
// 128 bits: the significand and the 64 bits after it, the last of which also stands for everything below.
//
// The order of the exceptions of one instruction is that of p. 113: a stack fault, an unsupported operand or an SNaN; a
// QNaN; another invalid operation or a divide by zero; a denormal operand; overflow and underflow; the inexact result.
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
RARE u128 fault(u64 words) { return give(default_nan, default_nan_se, words, fault_flags(words)); }
RARE u128 invalid(u64 words) { return give(default_nan, default_nan_se, words, x87_ie); }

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
RARE u128 beyond(u64 words, u64 flags, u64 sign, s64 e, u64 upper, u64 lower, u32 out) {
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
RARE bool settled(u64 sa, u64 ea, u64 sb, u64 eb, u64 words, u128 *out) {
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

extern "C" {

// Moves a value that raises nothing of its own: fld of a register and of 80 bits, fchs, fst of 80 bits and the like.
[[gnu::const]] u128 p18_x87_moved(u64 s, u64 se, u64 words) {
    if (LIKELY(!faulted(words)))
        return give(s, se, status(words, 0, words >> in_keep_c1 & 1 ? 0 : x87_c1));
    return fault(words);
}

// A number of 32 or 64 bits, as it is: an SNaN stays one. Bit 16 above the sign and exponent: it is a denormal number.
[[gnu::const]] u128 p18_x87_from_single(u64 v) {
    u64 sign = v >> 16 & no_sign, e = v >> 23 & 0xFF, s = v << 41 >> 1;
    if (LIKELY(e - 1 < 0xFE))
        return give(top_bit | s, sign | (e + bias - 127), 0);
    if (e)
        return give(top_bit | s, sign | no_exponent, 0);
    if (!s)
        return give(0, sign, 0);
    u32 by = __builtin_clzll(s);
    return give(s << by, sign | (1 + bias - 127 - by), 1);
}

[[gnu::const]] u128 p18_x87_from_double(u64 v) {
    u64 sign = v >> 48 & no_sign, e = v >> 52 & 0x7FF, s = v << 12 >> 1;
    if (LIKELY(e - 1 < 0x7FE))
        return give(top_bit | s, sign | (e + bias - 1023), 0);
    if (e)
        return give(top_bit | s, sign | no_exponent, 0);
    if (!s)
        return give(0, sign, 0);
    u32 by = __builtin_clzll(s);
    return give(s << by, sign | (1 + bias - 1023 - by), 1);
}

[[gnu::const]] u128 p18_x87_from_integer(u64 v) {
    if (!v)
        return 0;
    u64 sign = v >> 48 & no_sign, m = sign ? 0 - v : v;
    u32 by = __builtin_clzll(m);
    return give(m << by, sign | (bias + 63 - by), 0);
}

// fld of 32 and 64 bits, once widened
[[gnu::const]] u128 p18_x87_loaded(u64 s, u64 se, u64 words) {
    if (LIKELY(!faulted(words) && !(words >> in_denormal & 1) && !is_signaling(s, se)))
        return give(s, se, status(words, 0));
    if (faulted(words))
        return fault(words);
    return give(is_nan(s, se) ? quiet(s) : s, se, words, is_nan(s, se) ? x87_ie : x87_de);
}

// The sum; `minus` is no_sign for a - b.
[[gnu::const, gnu::noinline]] u128 p18_x87_add(u64 sa, u64 ea, u64 sb, u64 eb, u64 minus, u64 words) {
    u64 flags = 0;
    if (!LIKELY(is_normal(sa, ea) && is_normal(sb, eb) && !(words >> 32))) {
        u128 out;
        if (settled(sa, ea, sb, eb, words, &out))
            return out;
        bool ia = is_infinity(sa, ea), ib = is_infinity(sb, eb);
        if (ia && ib && (ea ^ eb ^ minus) & no_sign)
            return invalid(words);
        flags = denormal_flag(words, is_denormal(sa, ea) || is_denormal(sb, eb));
        if (stops(words, flags))
            return stopped(words);
        if (ia || ib)
            return infinity((ia ? ea : eb ^ minus) & no_sign, words, flags);
        if (!sa && !sb) {
            u64 za = ea & no_sign, zb = (eb ^ minus) & no_sign;
            return give(0, za == zb ? za : rounding_of(words) == downward ? no_sign : 0, words, flags);
        }
    }
    number a = normalized(sa, ea), b = normalized(sb, eb ^ minus);
    if (a.exponent < b.exponent || (a.exponent == b.exponent && a.significand < b.significand)) {
        number c = a;
        a = b, b = c;
    }
    wide w = moved_right(b.significand, 0, a.exponent - b.exponent);
    u128 y = u128(w.upper) << 64 | w.lower, x = u128(a.significand) << 64;
    if (a.sign == b.sign) {
        u128 z = x + y;
        if (z < x) {
            u64 lower = u64(z);
            return finish(words, flags, a.sign, a.exponent + 1, top_bit | u64(z >> 64) >> 1, u64(z >> 64) << 63 | lower >> 1 | (lower & 1),
                          left_out(words));
        }
        return finish(words, flags, a.sign, a.exponent, u64(z >> 64), u64(z), left_out(words));
    }
    u128 z = x - y;
    if (!z)
        return give(0, rounding_of(words) == downward ? no_sign : 0, words, flags);
    u32 by = u64(z >> 64) ? __builtin_clzll(u64(z >> 64)) : 64 + __builtin_clzll(u64(z));
    z <<= by;
    return finish(words, flags, a.sign, a.exponent - by, u64(z >> 64), u64(z), left_out(words));
}

[[gnu::const, gnu::noinline]] u128 p18_x87_multiply(u64 sa, u64 ea, u64 sb, u64 eb, u64 words) {
    u64 flags = 0, sign = (ea ^ eb) & no_sign;
    if (!LIKELY(is_normal(sa, ea) && is_normal(sb, eb) && !(words >> 32))) {
        u128 out;
        if (settled(sa, ea, sb, eb, words, &out))
            return out;
        bool infinite = is_infinity(sa, ea) || is_infinity(sb, eb), zero = is_zero(sa, ea) || is_zero(sb, eb);
        if (infinite && zero)
            return invalid(words);
        flags = denormal_flag(words, is_denormal(sa, ea) || is_denormal(sb, eb));
        if (stops(words, flags))
            return stopped(words);
        if (infinite)
            return infinity(sign, words, flags);
        if (zero)
            return give(0, sign, words, flags);
    }
    number a = normalized(sa, ea), b = normalized(sb, eb);
    u128 p = u128(a.significand) * b.significand;
    s64 e = a.exponent + b.exponent - s64(bias) + 1;
    if (!(p >> 127))
        p <<= 1, e--;
    return finish(words, flags, sign, e, u64(p >> 64), u64(p), left_out(words));
}

[[gnu::const, gnu::noinline]] u128 p18_x87_divide(u64 sa, u64 ea, u64 sb, u64 eb, u64 words) {
    u64 flags = 0, sign = (ea ^ eb) & no_sign;
    if (!LIKELY(is_normal(sa, ea) && is_normal(sb, eb) && !(words >> 32))) {
        u128 out;
        if (settled(sa, ea, sb, eb, words, &out))
            return out;
        bool ia = is_infinity(sa, ea), ib = is_infinity(sb, eb), za = is_zero(sa, ea), zb = is_zero(sb, eb);
        if ((ia && ib) || (za && zb))
            return invalid(words);
        if (zb && !ia)
            return infinity(sign, words, x87_ze);
        flags = denormal_flag(words, is_denormal(sa, ea) || is_denormal(sb, eb));
        if (stops(words, flags))
            return stopped(words);
        if (ia)
            return infinity(sign, words, flags);
        if (za || ib)
            return give(0, sign, words, flags);
    }
    number a = normalized(sa, ea), b = normalized(sb, eb);
    const u64 d = b.significand;
    s64 e = a.exponent - b.exponent + s64(bias);
    u64 q, lower;
    if (a.significand < d) {
        q = divided(a.significand, d);
        u64 rest = 0 - q * d, other = d - rest;
        lower = !rest ? 0 : rest > other ? u64{3} << 62 : rest == other ? top_bit : 1;
        e--;
    } else {                                             // 1 + the quotient of the rest, moved right once
        u64 more = divided(a.significand - d, d);
        q = top_bit | more >> 1, lower = more << 63 | (0 - more * d != 0);
    }
    return finish(words, flags, sign, e, q, lower, left_out(words));
}

// The root of 128 bits from that of the upper 64, by one divide: P. Zimmermann, Karatsuba Square Root, INRIA RR-3805.
[[gnu::const, gnu::noinline]] u128 p18_x87_root(u64 s, u64 se, u64 words) {
    u64 flags = 0;
    if (!LIKELY(is_normal(s, se) && !(se & no_sign) && !(words >> 32))) {
        u128 out;
        if (settled(s, se, s, se, words, &out))
            return out;
        if (is_zero(s, se))
            return give(s, se, words, 0);
        if (se & no_sign)
            return invalid(words);
        if (is_infinity(s, se))
            return give(s, se, words, 0);
        flags = denormal_flag(words, is_denormal(s, se));
        if (stops(words, flags))
            return stopped(words);
    }
    number a = normalized(s, se);
    const s64 e = a.exponent - s64(bias);
    const u64 t = e & 1 ? a.significand : a.significand >> 1, below = e & 1 ? 0 : a.significand << 63;
    u64 r = (t >> 31) / 3 + 0x5A9FBE77;                  // within 4.2 % of the root of t; each step squares that
    r = (r + t / r) >> 1;
    r = (r + t / r) >> 1;
    r = (r + t / r) >> 1;
    while (r >> 32 || r * r > t)
        r--;
    while (t - r * r > 2 * r)
        r++;
    u64 rest = t - r * r, n = rest << 31 | below >> 33;  // below has one bit at most, its uppermost
    u64 q = n / r, u = 2 * (n % r);
    u64 root = (r << 32) + q;
    s128 left = s128(u128(u) << 32) - s128(u128(q) * q);
    if (left < 0) {
        root--;
        left += 2 * s128(root) + 1;
    }
    u64 lower = left == 0 ? 0 : left > s128(root) ? u64{3} << 62 : 1;
    return finish(words, flags, 0, (e >> 1) + s64(bias), root, lower, left_out(words));
}

// fprem and, with `nearest`, fprem1. Of a difference of exponents of 64 and more the quotient is taken in parts of 32 to 63
// bits, so that the rest of the difference is a multiple of 32.
[[gnu::const, gnu::noinline]] u128 p18_x87_remainder(u64 sa, u64 ea, u64 sb, u64 eb, u64 nearest, u64 words) {
    u64 flags = 0;
    words &= ~(u64(x87_c2) << in_status);                // C0 and C3 stay without a quotient, as captured with NaNs
    if (!LIKELY(is_normal(sa, ea) && is_normal(sb, eb) && !(words >> 32))) {
        u128 out;
        if (settled(sa, ea, sb, eb, words, &out))
            return out;
        if (is_infinity(sa, ea) || is_zero(sb, eb))
            return invalid(words);
        flags = denormal_flag(words, is_denormal(sa, ea) || is_denormal(sb, eb));
        if (stops(words, flags))
            return stopped(words);
        words &= ~(u64(x87_conditions) << in_status);
        if (is_zero(sa, ea))
            return give(sa, ea, words, flags);
        if (is_infinity(sb, eb)) {
            number a = normalized(sa, ea);
            return finish(words, flags, a.sign, a.exponent, a.significand, 0, 0);
        }
    }
    words &= ~(u64(x87_conditions) << in_status);
    number a = normalized(sa, ea), b = normalized(sb, eb);
    const u64 d = b.significand;
    s64 far = a.exponent - b.exponent, e = b.exponent;
    u64 q = 0, rest = a.significand;
    if (far < 0) {
        e = a.exponent;
        if (nearest && far == -1 && rest > d)            // more than half of b: a - b, in units of half of b's
            rest = d - (rest - d), a.sign ^= no_sign, q = 1;
    } else {
        u64 bits = far;
        if (far >= 64) {
            bits = (far & 31) | 32;
            e += far - bits;
            flags |= x87_c2;
        }
        if (rest >= d)
            rest -= d, q = 1;
        if (bits) {
            u64 more = p18_divide(rest >> (64 - bits), rest << bits, d);
            rest = (rest << bits) - more * d;
            q = q << bits | more;
        }
        if (nearest && far < 64 && (rest > d - rest || (rest == d - rest && q & 1)))
            rest = d - rest, a.sign ^= no_sign, q++;
    }
    if (!(flags & x87_c2))
        flags |= (q & 1 ? x87_c1 : 0) | (q & 2 ? x87_c3 : 0) | (q & 4 ? x87_c0 : 0);
    if (!rest)
        return give(0, ea & no_sign, words, flags);
    u32 by = __builtin_clzll(rest);
    return finish(words, flags, a.sign, e - by, rest << by, 0, 0);
}

[[gnu::const, gnu::noinline]] u128 p18_x87_to_integral(u64 s, u64 se, u64 words) {
    u64 flags = 0;
    if (!LIKELY(is_normal(s, se) && !(words >> 32))) {
        u128 out;
        if (settled(s, se, s, se, words, &out))
            return out;
        if (is_zero(s, se) || is_infinity(s, se))
            return give(s, se, words, 0);
        flags = denormal_flag(words, true);
        if (stops(words, flags))
            return stopped(words);
    }
    const s64 e = s64(se & no_exponent) - s64(bias);
    const u64 sign = se & no_sign;
    if (e >= 63)
        return give(s, se, words, flags);
    if (e < 0) {                                         // 0 or 1
        bool up = grows(rounding_of(words), sign, false, e == -1 ? s : 1);
        return give(up ? top_bit : 0, sign | (up ? bias : 0), words, flags | x87_pe | (up ? x87_c1 : 0));
    }
    rounded v = cut(s, 0, 63 - e, rounding_of(words), sign);
    return give(v.significand ? v.significand : top_bit, v.significand ? se : se + 1, words,
                flags | (v.inexact ? x87_pe : 0) | (v.up ? x87_c1 : 0));
}

[[gnu::const, gnu::noinline]] u128 p18_x87_scale(u64 sa, u64 ea, u64 sb, u64 eb, u64 words) {
    u64 flags = 0;
    if (!LIKELY(is_normal(sa, ea) && is_normal(sb, eb) && !(words >> 32))) {
        u128 out;
        if (settled(sa, ea, sb, eb, words, &out))
            return out;
        bool ia = is_infinity(sa, ea), ib = is_infinity(sb, eb), za = is_zero(sa, ea), less = eb & no_sign;
        if ((ia && ib && less) || (za && ib && !less))   // p. 1082
            return invalid(words);
        flags = denormal_flag(words, is_denormal(sa, ea) || is_denormal(sb, eb));
        if (stops(words, flags))
            return stopped(words);
        if (ia || za)
            return give(sa, ea, words, flags);
        if (ib)
            return less ? give(0, ea & no_sign, words, flags) : infinity(ea & no_sign, words, flags);
    }
    number a = normalized(sa, ea);
    const s64 e = s64(eb & no_exponent) - s64(bias);
    s64 by = e < 0 ? 0 : e > 16 ? 0x20000 : s64(sb >> (63 - e));
    return finish(words, flags, a.sign, a.exponent + (eb & no_sign ? -by : by), a.significand, 0, 0);
}

// The two results of fxtract: the significand, and with `which` the exponent.
[[gnu::const, gnu::noinline]] u128 p18_x87_extract(u64 s, u64 se, u64 which, u64 words) {
    u64 flags = 0;
    if (!LIKELY(is_normal(s, se) && !(words >> 32))) {
        u128 out;
        if (settled(s, se, s, se, words, &out))
            return out;
        if (is_zero(s, se))
            return which ? infinity(no_sign, words, x87_ze) : give(s, se, words, x87_ze);
        if (is_infinity(s, se))
            return which ? infinity(0, words, 0) : give(s, se, words, 0);
        flags = denormal_flag(words, true);
    }
    number a = normalized(s, se);
    if (!which)
        return give(a.significand, a.sign | bias, words, flags);
    u128 e = p18_x87_from_integer(a.exponent - s64(bias));
    return give(u64(e), u64(e >> 64), words, flags);
}

// Two values against each other: only the upper half says something. Neither the relation nor a pop when the exception is
// not masked: p. 1034.
[[gnu::const]] u64 p18_x87_compare(u64 sa, u64 ea, u64 sb, u64 eb, u64 words) {
    u64 flags = 0, cleared = words >> in_keep_c1 & 1 ? 0 : x87_c1;
    bool unordered = false;
    if (!LIKELY(is_normal(sa, ea) && is_normal(sb, eb) && !(words >> 32 & ~u64(1 << (in_keep_c1 - 32) | 1 << (in_quiet - 32))))) {
        if (faulted(words)) {
            flags = fault_flags(words), cleared = x87_c1, unordered = true;
        } else if (is_unsupported(sa, ea) || is_unsupported(sb, eb)) {
            flags = x87_ie, unordered = true;
        } else if (is_nan(sa, ea) || is_nan(sb, eb)) {
            bool signals = is_signaling(sa, ea) || is_signaling(sb, eb) || !(words >> in_quiet & 1);
            flags = signals ? x87_ie : 0, unordered = true;
        } else {
            flags = denormal_flag(words, is_denormal(sa, ea) || is_denormal(sb, eb));
        }
    }
    u64 relation = 0x45;
    if (!unordered) {
        u64 xa = ea & no_exponent, xb = eb & no_exponent;
        xa += !xa, xb += !xb;                            // a denormal number has the exponent of the smallest normal ones
        bool negative = ea & no_sign, other = eb & no_sign;
        if (!sa && !sb)
            relation = 0x40;
        else if (negative != other)
            relation = negative;
        else if (xa == xb && sa == sb)
            relation = 0x40;
        else
            relation = (xa != xb ? xa < xb : sa < sb) != negative;
    }
    return u64(give(0, 0, words, flags, x87_ie | x87_de, cleared) >> 64) | relation << out_relation;
}

// C0 to C3 of fxam, p. 1109
[[gnu::const]] u64 p18_x87_examine(u64 s, u64 se, u64 empty) {
    u64 c = se & no_sign ? x87_c1 : 0;
    if (empty)
        return c | x87_c3 | x87_c0;
    if (LIKELY(is_normal(s, se)))
        return c | x87_c2;
    if (is_unsupported(s, se))
        return c;
    if (is_zero(s, se))
        return c | x87_c3;
    if (is_denormal(s, se))
        return c | x87_c3 | x87_c2;
    return c | x87_c0 | (is_infinity(s, se) ? x87_c2 : 0);
}

// For fst of 32 or 64 bits (`size`): the number itself is the lower half. An overflow or underflow that is not masked keeps
// it from being stored, and then neither C1 nor the inexact result is told: p. 238.
[[gnu::const, gnu::noinline]] u128 p18_x87_narrowed(u64 s, u64 se, u64 size, u64 words) {
    const bool single = size == 32;
    const u32 out = single ? 40 : 11, to_fraction = single ? 41 : 12;
    const s64 greatest = single ? 254 : 2046, less = single ? s64(bias) - 127 : s64(bias) - 1023;
    const u64 sign = se & no_sign ? (single ? u64{1} << 31 : top_bit) : 0;
    const u32 at_exponent = single ? 23 : 52;
    constexpr u64 all = x87_ie | x87_oe | x87_ue;
    auto packed = [&](u64 e, u64 significand) { return sign | e << at_exponent | significand << 1 >> to_fraction; };
    if (!LIKELY(is_normal(s, se) && !(words >> 32))) {
        u128 out_;
        if (settled(s, se, s, se, words, &out_)) {
            const u64 n = u64(out_), upper = u64(out_ >> 64);
            const u64 negative = upper & no_sign ? (single ? u64{1} << 31 : top_bit) : 0;
            return u128(upper) << 64 | negative | u64(greatest + 1) << at_exponent | n << 1 >> to_fraction;
        }
        if (is_infinity(s, se))
            return give(packed(greatest + 1, 0), 0, words, 0);
        if (is_zero(s, se))
            return give(sign, 0, words, 0);
    }
    number a = normalized(s, se);
    const s64 e = a.exponent - less;
    const rounding r = rounding_of(words);
    rounded v = cut(a.significand, 0, out, r, a.sign);
    const s64 after = e + !v.significand;
    if (LIKELY(e >= 1 && after <= greatest))
        return give(packed(after, v.significand), 0, words, (v.inexact ? x87_pe : 0) | (v.up ? x87_c1 : 0));
    if (after > greatest) {
        if (!(words & x87_oe))
            return give(0, 0, words, x87_oe, all);
        if (r == to_nearest || r == (a.sign ? downward : upward))
            return give(packed(greatest + 1, 0), 0, words, x87_oe | x87_pe | x87_c1);
        return give(packed(greatest, ~u64{0}), 0, words, x87_oe | x87_pe);
    }
    if (after < 1 && !(words & x87_ue))
        return give(0, 0, words, x87_ue, all);
    wide d = moved_right(a.significand, 0, 1 - e);
    v = cut(d.upper, d.lower, out, r, a.sign);
    return give(packed(v.significand >> 63, v.significand), 0, words,
                (v.inexact ? x87_pe : 0) | (v.inexact && after < 1 ? x87_ue : 0) | (v.up ? x87_c1 : 0));
}

}  // extern "C"

namespace {

struct whole {
    u64 magnitude, flags;
    bool fits;            // in 64 bits, and it was a number
};

inline whole to_whole(u64 s, u64 se, u64 words) {
    const s64 e = s64(se & no_exponent) - s64(bias);
    if (faulted(words) || is_unsupported(s, se) || e > 63)
        return {0, 0, false};
    if (e == 63)
        return {s, 0, true};
    u64 m = e < 0 ? 0 : s >> (63 - e), rest = e < -1 ? s != 0 : e == -1 ? s : s << (e + 1);
    bool up = grows(rounding_of(words), se & no_sign, m & 1, rest);
    return {m + up, (rest ? x87_pe : 0) | (up ? x87_c1 : 0), true};
}

}  // namespace

extern "C" {

// For fist, and with the rounding set to zero fisttp, of `size` bits: the integer indefinite is the lowest number.
[[gnu::const, gnu::noinline]] u128 p18_x87_to_integer(u64 s, u64 se, u64 size, u64 words) {
    whole w = to_whole(s, se, words);
    const u64 negative = se & no_sign ? 1 : 0, lowest = u64{1} << (size - 1);
    if (LIKELY(w.fits && w.magnitude < lowest + negative))
        return give(negative ? 0 - w.magnitude : w.magnitude, 0, words, w.flags);
    return give(0 - lowest, 0, words, faulted(words) ? fault_flags(words) : x87_ie);
}

// fbstp: 18 digits and the sign, in 64 and 16 bits; the indefinite is that of p. 222
[[gnu::const, gnu::noinline]] u128 p18_x87_to_decimal(u64 s, u64 se, u64 words) {
    whole w = to_whole(s, se, words);
    if (!w.fits || w.magnitude >= 1000000000000000000)
        return give(0xC000000000000000, 0xFFFF, words, faulted(words) ? fault_flags(words) : x87_ie);
    u64 v = w.magnitude, lower = 0, upper = se & no_sign;
    for (u32 k = 0; k < 8; k++, v /= 100)
        lower |= (v % 100 / 10 << 4 | v % 10) << 8 * k;
    upper |= v / 10 << 4 | v % 10;
    return give(lower, upper, words, w.flags);
}

[[gnu::const, gnu::noinline]] u128 p18_x87_from_decimal(u64 lower, u64 upper) {
    u64 v = (upper >> 4 & 15) * 10 + (upper & 15);
    for (s64 at = 60; at >= 0; at -= 4)
        v = v * 10 + (lower >> at & 15);
    u128 n = p18_x87_from_integer(v);
    return n | u128(upper & no_sign) << 64;
}

// fnstenv, and with `all` fnsave: the 32-bit format of p. 219. What it calls reserved is 0, and so are the selectors, as a
// processor that no longer has them stores them (p. 217). After it the exceptions are masked, or everything is as
// after fninit.
void p18_x87_save(state *s, u64 at, u64 all) {
    const u64 top = s->x87_status >> 11 & 7;
    u32 tags = 0;                                        // p. 216
    for (u32 k = 0; k < 8; k++) {
        const x87_value &v = s->x87[k];
        u32 tag = !(s->x87_tag >> k & 1) ? 3 : is_normal(v.significand, v.sign_exponent) ? 0 : is_zero(v.significand, v.sign_exponent) ? 1 : 2;
        tags |= tag << 2 * k;
    }
    store<u32>(at, u32(s->x87_control));
    store<u32>(at + 4, u32(s->x87_status));
    store<u32>(at + 8, tags);
    store<u32>(at + 12, u32(s->x87_ip));
    store<u32>(at + 16, u32(s->x87_opcode) << 16);
    store<u32>(at + 20, u32(s->x87_dp));
    store<u32>(at + 24, 0);
    if (!all) {
        s->x87_control |= 0x3F;
        s->x87_status &= ~u64(x87_es | x87_busy);
        return;
    }
    for (u32 k = 0; k < 8; k++) {
        const x87_value &v = s->x87[(top + k) & 7];
        store<u64>(at + 28 + 10 * k, v.significand);
        store<u16>(at + 36 + 10 * k, u16(v.sign_exponent));
    }
    s->x87_control = x87_initial_control;
    s->x87_status = s->x87_tag = s->x87_ip = s->x87_dp = s->x87_opcode = 0;
}

// fldenv, and with `all` frstor
void p18_x87_restore(state *s, u64 at, u64 all) {
    u32 word[7];
    x87_value value[8];
    for (u32 k = 0; k < 7; k++)
        word[k] = load<u32>(at + 4 * k);
    for (u32 k = 0; all && k < 8; k++)
        value[k] = {load<u64>(at + 28 + 10 * k), load<u16>(at + 36 + 10 * k)};
    const u64 top = word[1] >> 11 & 7;
    s->x87_control = (word[0] & 0x1F3F) | 0x40;
    u64 flags = word[1] & 0x7F7F;
    s->x87_status = flags | (flags & ~s->x87_control & 0x3F ? x87_es | x87_busy : 0);
    u64 tag = 0;
    for (u32 k = 0; k < 8; k++)
        tag |= u64{(word[2] >> 2 * k & 3) != 3} << k;
    s->x87_tag = tag;
    s->x87_ip = word[3];
    s->x87_opcode = word[4] >> 16 & 0x7FF;
    s->x87_dp = word[5];
    for (u32 k = 0; all && k < 8; k++)
        s->x87[(top + k) & 7] = value[k];
}

}  // extern "C"

}  // namespace p18
