// The transcendental functions of the x87, computed with integers (the numbers: routines/x87_number.h). Page numbers are those
// of the PDF of Intel's combined manual, 325462.
//
// A result is computed to some 120 bits and then rounded once to 64, whatever the precision setting says, as the processors
// do. The manual asks for less than one unit in the last place to nearest and 1.5 in the other modes (p. 230). Nothing but
// a few operands has an exact result: the last bit of every other one is set, so that it is never taken for exact or half way.
//
// The angle is reduced by Pi, the pi of 66 bits (p. 229): the rest of the division is exact, and an angle up to pi/4 is
// taken as it is.
#include "x87_tables.h"

namespace p18 {

namespace {

// m / 2^127 * 2^e; bit 127 of m is set
struct real {
    u128 m;
    s64 e;
};

// the upper 128 bits of the product, up to 2 less than they are
inline u128 high(u128 a, u128 b) {
    const u64 a1 = u64(a >> 64), a0 = u64(a), b1 = u64(b >> 64), b0 = u64(b);
    const u128 x = u128(a1) * b0, y = u128(a0) * b1;
    return u128(a1) * b1 + (x >> 64) + (y >> 64) + ((u128(u64(x)) + u64(y)) >> 64);
}
inline u64 high(u64 a, u64 b) { return u64(u128(a) * b >> 64); }

inline u32 zeros(u128 v) { return u64(v >> 64) ? __builtin_clzll(u64(v >> 64)) : 64 + __builtin_clzll(u64(v)); }
inline u128 right(u128 v, s64 by) { return by < 128 ? v >> by : 0; }

// v / 2^127 * 2^e, v not 0
inline real normal(u128 v, s64 e) {
    u32 by = zeros(v);
    return {v << by, e - by};
}

// the sum of c[n] z^n, or with `alternating` of c[n] (-z)^n; z and the sum as fractions of 2^128
template <u32 count> inline u128 sum(const series<count> &s, u128 z, bool alternating) {
    const u64 upper = u64(z >> 64), sign = alternating ? ~u64{0} : 0;
    u64 p = u64(s.c[count - 1] >> 64);
    u32 n = count - 1;
#pragma clang loop unroll(full)
    for (; n > s.narrow; n--)
        p = u64(s.c[n - 1] >> 64) + ((high(upper, p) >> s.by[n - 1] ^ sign) - sign);
    u128 q = u128(p) << 64;
    const u128 wide_sign = alternating ? ~u128{0} : 0;
#pragma clang loop unroll(full)
    for (; n > 0; n--)
        q = s.c[n - 1] + ((high(z, q) >> s.by[n - 1] ^ wide_sign) - wide_sign);
    return q >> s.first;
}

// a / b, cut off; rest / b.m is what was, of the last bit
inline real quotient(real a, real b, u128 *rest) {
    const bool less = a.m < b.m;
    const u64 b1 = u64(b.m >> 64), b0 = u64(b.m);
    u128 r = less ? a.m : a.m >> 1, q = 0;
    for (u32 k = 0; k < 2; k++) {
        u64 digit = u64(r >> 64) >= b1 ? ~u64{0} : p18_divide(u64(r >> 64), u64(r), b1);
        u128 left = r - u128(digit) * b1;
        while (!(left >> 64) && u128(digit) * b0 > left << 64)
            digit--, left += b1;
        r = (left << 64) - u128(digit) * b0;
        q = q << 64 | digit;
    }
    *rest = r;
    return {q, a.e - b.e - less};
}

// To 64 bits, with what is found on the way. `exact`: the 128 bits are the result.
inline u128 finish(u64 words, u64 flags, u64 sign, real v, bool exact = false) {
    return finish(words, flags, sign, v.e + s64(bias), u64(v.m >> 64), u64(v.m) | !exact, 0);
}

// ---- sine, cosine, tangent

// a normal number below 2^63
inline bool is_angle(u64 s, u64 se) { return (se & no_exponent) - 1 < bias + 62 && s >> 63; }

// The first look at an angle that is none such, or that a fault was found for. From 2^63 on C2 is set and the angle stays,
// without an exception (p. 1084), even when there is no place for a second result.
RARE inline bool settled(u64 s, u64 se, bool cosine, u64 words, u64 *flags, u128 *out) {
    if (is_normal(s, se) && !is_angle(s, se) && !(words >> in_underflow & 1))
        return *out = give(s, se, words, x87_c2), true;
    if (settled(s, se, s, se, words, out))
        return true;
    if (is_infinity(s, se))
        return *out = invalid(words), true;
    if (is_zero(s, se))
        return *out = cosine ? give(top_bit, bias, words, 0) : give(s, se, words, 0), true;
    *flags = denormal_flag(words, is_denormal(s, se));
    return stops(words, *flags) && (*out = stopped(words), true);
}

struct angle {
    real r;               // up to pi/4, exact
    u32 quadrant;         // how many times pi/2 was taken away
    bool negative;        // the rest is
};

inline angle reduced(number a) {
    constexpr u64 quarter = 0xC90FDAA22168C234;          // pi/4, cut off
    const s64 e = a.exponent - s64(bias);
    if (e < -1 || (e == -1 && a.significand <= quarter))
        return {{u128(a.significand) << 64, e}, 0, false};
    // in units of 2^-65 the angle and Pi/2 are whole numbers
    constexpr u128 half = wide_number(3, 0x243F6A8885A308D3);
    constexpr u64 inverse = 0x517CC1B727220A95;          // 2^128 / half
    const u128 x = u128(a.significand) << (e + 2);
    u64 q = u64((u128(u64(x >> 64)) * inverse + high(u64(x), inverse)) >> 64);
    u128 r = x - half * q;
    while (r >= half)
        r -= half, q++;
    const bool negative = r > half >> 1;
    if (negative)
        r = half - r, q++;
    return {normal(r, 62), u32(q & 3), negative};        // never 0: `half` is odd and has more than 64 bits
}

constexpr s64 small = -60;            // below 2^-60 the next term of a series is below 2^-120 of the first

inline u128 squared(real r) {
    u128 v = right(r.m, -1 - r.e);
    return high(v, v);
}

inline real sine(real r, u128 z) {
    u128 less = high(r.m, high(z, sum(sine_series, z, true)));
    return normal(r.m - (less ? less : 1), r.e);
}

inline real cosine(u128 z) {
    u128 less = high(z, sum(cosine_series, z, true));
    return {0 - (less ? less : 1), -1};
}

inline real tangent(real r, bool inverse) {
    u128 rest;
    if (r.e < small) {
        if (!inverse)
            return {r.m | 1, r.e};
        real v = quotient({u128{1} << 127, 0}, r, &rest);
        return normal(v.m - 1, v.e);
    }
    const u128 z = squared(r);
    const real s = sine(r, z), c = cosine(z);
    return inverse ? quotient(c, s, &rest) : quotient(s, c, &rest);
}

// ---- logarithm

// log2 of (1 + v) c 2^k, where v is up to 1/64 and c goes by the table
struct logarithm {
    real size;            // m is 0 for 0
    bool negative, exact;
};

inline logarithm logarithm_of(real v, bool negative, s64 k, s128 of_c) {
    real g = {0, 0};
    if (v.m) {                        // log2 (1 + v) = 2 / ln 2 (s + s^3/3 + s^5/5 ...), s = v / (2 + v)
        const u128 half = right(v.m, 1 - v.e), one = u128{1} << 127;
        u128 rest;
        const real s = quotient({v.m, v.e - 1}, normal(negative ? one - half : one + half, 0), &rest);
        const u128 z = squared(s), t = high(s.m, half_log2_e);
        g = normal(t + high(t, high(z, sum(odd_series, z, false))), s.e + 2);
        if (!k && !of_c)
            return {g, negative, false};
    }
    // a whole number and a fraction of 2^126
    const u128 mask = (u128{1} << 126) - 1, part = v.m ? right(g.m, 1 - g.e) : 0;
    const s128 fraction = of_c + (negative ? -s128(part) : s128(part));
    s64 whole = k + s64(fraction >> 126);
    u128 lower = u128(fraction) & mask;
    const bool below = whole < 0;
    if (below) {
        whole = lower ? ~whole : -whole;
        lower = lower ? mask + 1 - lower : 0;
    }
    const bool exact = !v.m && !of_c;
    if (!whole)
        return {lower ? normal(lower, 1) : real{0, 0}, below, exact};
    const u32 by = __builtin_clzll(whole);
    return {{u128(whole) << (64 + by) | lower << 2 >> (64 - by), 63 - s64(by)}, below, exact};
}

// of m / 2^127 * 2^k, bit 127 of m set and its last 9 clear
inline logarithm logarithm_of(u128 m, s64 k) {
    const u32 n = u32(m >> 121) & 63;
    const u128 one = u128{1} << 127, near = (m >> 8) * reciprocals[n];
    const bool negative = near < one;
    const u128 v = negative ? one - near : near - one;
    return logarithm_of(v ? normal(v, 0) : real{0, 0}, negative, k + (n >= 27), s128(logarithms[n]));
}

inline u128 times(logarithm l, number y, u64 words, u64 flags) {
    const u64 sign = y.sign ^ (l.negative ? no_sign : 0);
    if (!l.size.m)
        return give(0, sign, words, flags);
    return finish(words, flags, sign, normal(high(l.size.m, u128(y.significand) << 64), l.size.e + y.exponent - s64(bias) + 1), l.exact);
}

// ---- arctangent

// of a / b, a not above b, both above 0
inline real arctangent(number a, number b) {
    const s64 less = b.exponent - a.exponent;
    u64 n = 0;                        // 64 a / b, to the nearest
    if (less < 8)
        n = ((a.significand >> less >> 7) / (b.significand >> 14) + 1) >> 1;
    real d;
    bool negative = false;
    u128 rest;
    if (!n) {
        d = quotient({u128(a.significand) << 64, a.exponent}, {u128(b.significand) << 64, b.exponent}, &rest);
    } else {                          // atan (a / b) = atan t + atan ((a - t b) / (b + t a)), t = n / 64
        const u128 x = a.significand, y = u128(b.significand) << less, p = x << 6, q = y * n;
        if (p == q)
            return normal(arctangents[n], -1);
        negative = p < q;
        d = quotient(normal(negative ? q - p : p - q, 0), normal((y << 6) + x * n, 0), &rest);
    }
    if (!n && d.e < -33) {            // q - q^3/3 in 192 bits: with 128 it may fall on the wrong side of a middle
        const u64 divisor = b.significand, m = u64(d.m >> 64), left = u64(rest >> 64);
        const u64 digit = left >= divisor ? ~u64{0} : p18_divide(left, u64(rest), divisor);
        const u128 cube = right(u128(high(m, high(m, m))) * 0x5555555555555555, -66 - 2 * d.e);
        const u128 c = cube ? cube : 1;
        return normal(d.m - u64(c >> 64) - (digit < u64(c)), d.e);
    }
    const u128 z = squared(d);
    const u128 lower = high(d.m, high(z, sum(odd_series, z, true)));
    if (!n)
        return normal(d.m - lower, d.e);
    const u128 v = right(d.m - lower, -1 - d.e);
    return normal(negative ? arctangents[n] - v : arctangents[n] + v, -1);
}

// base + or - v, base a fraction of 2^126
inline real from_base(u128 base, real v, bool minus) {
    const u128 part = v.m ? right(v.m, 1 - v.e) : 0;
    return normal(minus ? base - part : base + part, 1);
}

}  // namespace

extern "C" {

// fsin, fcos and the two results of fsincos: with `which` the cosine
[[gnu::const, gnu::noinline]] u128 p18_x87_sine(u64 s, u64 se, u64 which, u64 words) {
    u64 flags = 0;
    words &= ~(u64{x87_c2} << in_status);
    if (!LIKELY(is_angle(s, se) && !(words >> 32))) {
        u128 out;
        if (settled(s, se, which, words, &flags, &out))
            return out;
    }
    const number a = normalized(s, se);
    const angle v = reduced(a);
    const u128 z = squared(v.r);
    const u32 turned = v.quadrant + u32(which);          // cos x = sin (x + pi/2)
    const bool by_cosine = turned & 1;
    const bool minus = ((turned & 2) != 0) ^ (!which && a.sign) ^ (!by_cosine && v.negative);
    return finish(words, flags, minus ? no_sign : 0, by_cosine ? cosine(z) : sine(v.r, z));
}

[[gnu::const, gnu::noinline]] u128 p18_x87_tangent(u64 s, u64 se, u64 words) {
    u64 flags = 0;
    words &= ~(u64{x87_c2} << in_status);
    if (!LIKELY(is_angle(s, se) && !(words >> 32))) {
        u128 out;
        if (settled(s, se, false, words, &flags, &out))
            return out;
    }
    const number a = normalized(s, se);
    const angle v = reduced(a);
    const bool odd = v.quadrant & 1;
    return finish(words, flags, a.sign ^ (odd != v.negative ? no_sign : 0), tangent(v.r, odd));
}

// 2^x - 1. The manual leaves it open what a number beyond 1 gives (p. 1011): here it stays as it is.
[[gnu::const, gnu::noinline]] u128 p18_x87_power(u64 s, u64 se, u64 words) {
    u64 flags = 0;
    if (!LIKELY(is_normal(s, se) && !(words >> 32))) {
        u128 out;
        if (settled(s, se, s, se, words, &out))
            return out;
        if (is_zero(s, se) || is_infinity(s, se))
            return give(s, se, words, 0);
        flags = x87_de;
        if (stops(words, flags))
            return stopped(words);
    }
    const number a = normalized(s, se);
    const s64 e = a.exponent - s64(bias);
    if (e >= 0)
        return e == 0 && s == top_bit && a.sign ? give(top_bit, no_sign | (bias - 1), words, 0) : give(s, se, words, 0);
    const bool negative = a.sign != 0;
    const u128 x = u128(a.significand) << 64;
    if (e < -5) {
        const u128 t = high(x, ln_2), v = right(t, -1 - e), more = high(t, high(v, sum(power_series, v, negative)));
        return finish(words, flags, a.sign, normal(negative ? t - more : t + more, e));
    }
    const u128 fixed = x >> (-1 - e);                     // x = n/32 + h, n not 0
    const u32 n = u32(fixed >> 123);
    const u128 t = high(fixed & ((u128{1} << 123) - 1), ln_2), more = high(t, high(t, sum(power_series, t, negative)));
    if (negative) {                                      // 1 - 2^-x = (1 - 2^(-n/32)) + 2^(-n/32) (1 - 2^-h)
        const u128 p = powers[32 - n];
        return finish(words, flags, no_sign, normal(high(p, t - more) - p, -1));
    }
    return finish(words, flags, 0, normal((high(powers[n], t + more) << 1) + (powers[n] << 1), -1));
}

// st1 log2 st0, and with `plus_one` st1 log2 (st0 + 1): s and se are st0. p. 1126 and 1128
[[gnu::const, gnu::noinline]] u128 p18_x87_logarithm(u64 s, u64 se, u64 sy, u64 ey, u64 plus_one, u64 words) {
    u64 flags = 0;
    const u64 sign = ey & no_sign;
    if (!LIKELY(is_normal(s, se) && is_normal(sy, ey) && !(words >> 32))) {
        u128 out;
        if (settled(sy, ey, s, se, words, &out))
            return out;
        const bool endless = is_infinity(sy, ey), nothing = is_zero(sy, ey);
        if (is_zero(s, se)) {
            if (plus_one ? endless : nothing)
                return invalid(words);
            if (!plus_one)
                return infinity(sign ^ no_sign, words, endless ? 0 : x87_ze);
            flags = denormal_flag(words, is_denormal(sy, ey));
            return stops(words, flags) ? stopped(words) : give(0, (se ^ ey) & no_sign, words, flags);
        }
        // less: the logarithm is below 0; one: it is 0
        const bool less = plus_one ? se & no_sign : (se & no_exponent) < bias, one = !plus_one && s == top_bit && se == bias;
        if (((se & no_sign) && (!plus_one || (se & no_exponent) >= bias)) || (is_infinity(s, se) && nothing) || (one && endless))
            return invalid(words);
        flags = denormal_flag(words, is_denormal(s, se) || is_denormal(sy, ey));
        if (stops(words, flags))
            return stopped(words);
        if (endless || is_infinity(s, se))
            return infinity(sign ^ (less ? no_sign : 0), words, flags);
        if (nothing)
            return give(0, sign ^ (less ? no_sign : 0), words, flags);
    }
    const number x = normalized(s, se), y = normalized(sy, ey);
    const s64 e = x.exponent - s64(bias);
    const u128 m = u128(x.significand) << 64;
    if (!plus_one)
        return x.sign ? invalid(words) : times(logarithm_of(m, e), y, words, flags);
    if (e < -7)
        return times(logarithm_of({m, e}, x.sign != 0, 0, 0), y, words, flags);
    if (e >= 0 && x.sign)                                // beyond what the manual defines, as is all above 1 - sqrt 1/2
        return invalid(words);
    if (e > 80)                                          // of the 1 only that it is there
        return times(logarithm_of(m | u128{1} << 40, e), y, words, flags);
    const u128 one = u128{1} << (80 - e), v = u128(x.significand) << 17;       // units of 2^(e - 80)
    const real w = normal(x.sign ? one - v : one + v, 47 + e);
    return times(logarithm_of(w.m, w.e), y, words, flags);
}

// The angle of the point st0, st1: s and se are st0. p. 1068
[[gnu::const, gnu::noinline]] u128 p18_x87_arctangent(u64 s, u64 se, u64 sy, u64 ey, u64 words) {
    u64 flags = 0;
    const u64 sign = ey & no_sign;
    const bool left = se & no_sign;
    if (!LIKELY(is_normal(s, se) && is_normal(sy, ey) && !(words >> 32))) {
        u128 out;
        if (settled(sy, ey, s, se, words, &out))
            return out;
        flags = denormal_flag(words, is_denormal(s, se) || is_denormal(sy, ey));
        if (stops(words, flags))
            return stopped(words);
        const bool high_x = is_infinity(s, se), high_y = is_infinity(sy, ey);
        if (high_x && high_y) {                          // pi/4 or 3 pi/4
            const real quarter = {pi, -1};
            return finish(words, flags, sign, left ? from_base(half_pi, quarter, false) : quarter);
        }
        if (is_zero(sy, ey) || high_x)
            return left ? finish(words, flags, sign, normal(pi, 1)) : give(0, sign, words, flags);
        if (is_zero(s, se) || high_y)
            return finish(words, flags, sign, normal(half_pi, 1));
    }
    const number x = normalized(s, se), y = normalized(sy, ey);
    const bool steep = y.exponent > x.exponent || (y.exponent == x.exponent && y.significand > x.significand);
    const real v = steep ? arctangent(x, y) : arctangent(y, x);
    return finish(words, flags, sign, steep ? from_base(half_pi, v, !left) : left ? from_base(pi, v, true) : v);
}

}  // extern "C"

}  // namespace p18
