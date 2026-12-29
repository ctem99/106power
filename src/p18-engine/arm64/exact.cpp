// Floating point by Arm's own rules, in integers: every instruction of the families `floats` and `vectors` that looks at FPCR, one
// at a time (exact.h). It is what the modes other than the ordinary one use, and what POWER8's operation gives way to where the two
// differ. The names in quotation marks are functions of Arm's shared pseudocode (DDI 0487 N.a.a), as is the order in which
// flags are raised. Also the few integer instructions that have no short sequence on POWER8.
#include "exact.h"
#include "../routines/routine.h"
#include "state.h"

namespace p18::arm64 {
namespace {

using namespace exact;
using s8 = signed char;
using s32 = int;
using u128 = unsigned __int128;
using s128 = __int128;

struct format {
    u32 bits, fraction;                  // F
    constexpr u32 exponents() const { return (1u << (bits - fraction - 1)) - 1; }     // all ones
    constexpr u64 sign() const { return u64{1} << (bits - 1); }
    constexpr u64 infinity() const { return u64{exponents()} << fraction; }
    constexpr u64 quiet() const { return u64{1} << (fraction - 1); }
    constexpr u64 default_nan() const { return infinity() | quiet(); }
    constexpr u64 all() const { return bits == 64 ? ~u64{0} : (u64{1} << bits) - 1; }
};
constexpr format formats[] = {{8, 3}, {16, 10}, {32, 23}, {64, 52}};        // by log2 of the bytes
constexpr s32 least_exponent(const format &f) { return 2 - s32(f.exponents() / 2 + 1); }    // of a normal number: -14, -126, -1022
static_assert(least_exponent(formats[1]) == -14 && least_exponent(formats[2]) == -126 && least_exponent(formats[3]) == -1022);

enum kind : u32 { is_zero, is_finite, is_infinite, is_quiet, is_signaling };

struct number {                          // finite: m * 2^e, m not 0; its lowest bit may stand for something smaller too
    kind k;
    bool sign;
    s32 e;
    u128 m;
    u64 bits;                            // as it was
    bool nan() const { return k >= is_quiet; }
};

u32 top(u128 m) {                        // the place of the highest bit
    const u64 high = u64(m >> 64);
    return high ? 127 - u32(__builtin_clzll(high)) : 63 - u32(__builtin_clzll(u64(m)));
}

struct unit {
    u64 fpcr, raised = 0;                // the flags of FPSR
    u64 flushed = 0;                     // UFC of a result made zero, which never traps
    rounding mode;

    explicit unit(u64 fpcr) : fpcr(fpcr), mode(rounding(fpcr >> 22 & 3)) {}

    // "FPUnpack"; `converts`: "FPUnpackCV"
    number take(u64 v, const format &f, bool converts = false) {
        v &= f.all();
        number n{is_finite, (v & f.sign()) != 0, 0, 0, v};
        const u32 exponent = u32(v >> f.fraction) & f.exponents();
        const u64 part = v & ((u64{1} << f.fraction) - 1);
        if (!exponent) {
            const bool flush = f.bits == 16 ? !converts && fpcr & fpcr_fz16 : (fpcr & fpcr_fz) != 0;
            if (!part || flush) {
                if (part && f.bits != 16)
                    raised |= fpsr_idc;
                n.k = is_zero;
                return n;
            }
            n.m = part;
            n.e = least_exponent(f) - s32(f.fraction);
        } else if (exponent == f.exponents() && !(f.bits == 16 && converts && fpcr & fpcr_ahp)) {
            n.k = !part ? is_infinite : part & f.quiet() ? is_quiet : is_signaling;
        } else {
            n.m = part | u64{1} << f.fraction;
            n.e = least_exponent(f) + s32(exponent) - 1 - s32(f.fraction);
        }
        return n;
    }

    // "FPRound", "FPRoundCV"
    u64 give(bool sign, u128 m, s32 e, const format &f, rounding r, bool converts = false) {
        const u64 s = sign ? f.sign() : 0;
        const s32 least = least_exponent(f), exponent = s32(top(m)) + e;
        if (exponent < least && (f.bits == 16 ? !converts && fpcr & fpcr_fz16 : (fpcr & fpcr_fz) != 0)) {
            flushed = fpsr_ufc;
            return s;
        }
        const s32 last = (exponent < least ? least : exponent) - s32(f.fraction), down = last - e;       // the exponent of the last bit
        u64 whole;
        u32 rest;                        // of what is left out: 0 none, 1 less than half, 2 half, 3 more
        if (down <= 0) {
            whole = u64(m << -down), rest = 0;
        } else if (down > 127) {
            whole = 0, rest = 1;
        } else {
            const u128 left = m & ((u128{1} << down) - 1), half = u128{1} << (down - 1);
            whole = u64(m >> down), rest = !left ? 0 : left < half ? 1 : left == half ? 2 : 3;
        }
        if (exponent < least && (rest || fpcr & fpsr_ufc << 8))
            raised |= fpsr_ufc;
        bool up = false, to_infinity = true;
        switch (r) {
        case nearest_even: up = rest == 3 || (rest == 2 && whole & 1); break;
        case upward: up = rest && !sign, to_infinity = !sign; break;
        case downward: up = rest && sign, to_infinity = sign; break;
        case to_odd: up = rest && !(whole & 1), to_infinity = false; break;
        default: to_infinity = false;
        }
        whole += up;
        // the hidden bit adds 1 to the exponent, and so does a fraction that was rounded up to the next
        u64 result = (u64(u32(last + s32(f.fraction) - least)) << f.fraction) + whole;
        if (f.bits == 16 && converts && fpcr & fpcr_ahp) {
            if (result >= f.sign()) {
                raised |= fpsr_ioc;
                return s | (f.sign() - 1);
            }
        } else if (result >= f.infinity()) {
            raised |= fpsr_ofc | fpsr_ixc;
            return s | (to_infinity ? f.infinity() : f.infinity() - 1);
        }
        if (rest)
            raised |= fpsr_ixc;
        return s | result;
    }
    u64 give(bool sign, u128 m, s32 e, const format &f) { return give(sign, m, e, f, mode); }

    u64 invalid(const format &f) {
        raised |= fpsr_ioc;
        return f.default_nan();
    }
    u64 nan(const number &n, const format &f) {          // "FPProcessNaN"
        if (n.k == is_signaling)
            raised |= fpsr_ioc;
        return fpcr & fpcr_dn ? f.default_nan() : n.bits | f.quiet();
    }
    // "FPProcessNaNs", "FPProcessNaNs3": a signaling one before a quiet one, else the first
    bool nans(const number &a, const number &b, const format &f, u64 *result) {
        if (!a.nan() && !b.nan())
            return false;
        *result = nan(a.k == is_signaling || (a.nan() && b.k != is_signaling) ? a : b, f);
        return true;
    }
    u64 zero_by_mode(const format &f) const { return mode == downward ? f.sign() : 0; }        // the sum of two that cancel

    // The sum of finite numbers, one of which may be 0, exact but for the last bit of m, which also stands for what is below it.
    static bool sum(const number &a, const number &b, number *r) {       // false: it is 0
        const number *x = &a, *y = &b;
        if (a.k == is_zero || b.k == is_zero) {
            *r = a.k == is_zero ? b : a;
            return r->k != is_zero;
        }
        if (s32(top(b.m)) + b.e > s32(top(a.m)) + a.e)
            x = &b, y = &a;
        const u32 up = 125 - top(x->m);
        const u128 m = x->m << up;
        const s32 e = x->e - s32(up), by = e - y->e;     // y's m goes down by so many
        u128 n;
        if (by <= 0)
            n = y->m << -by;
        else if (by > 127)
            n = 1;
        else
            n = y->m >> by | ((y->m & ((u128{1} << by) - 1)) != 0);
        *r = {is_finite, x->sign, e, 0, 0};
        if (x->sign == y->sign)
            r->m = m + n;
        else if (m >= n)
            r->m = m - n;
        else
            r->m = n - m, r->sign = y->sign;
        return r->m != 0;
    }

    static number product(const number &a, const number &b) {
        number r{a.k == is_zero || b.k == is_zero ? is_zero : is_finite, a.sign != b.sign, a.e + b.e, 0, 0};
        r.m = r.k == is_zero ? 0 : u128(u64(a.m)) * u64(b.m);
        return r;
    }
    static bool impossible(const number &a, const number &b) {           // the product of 0 and infinity
        return (a.k == is_infinite && b.k == is_zero) || (a.k == is_zero && b.k == is_infinite);
    }

    u64 added(number a, number b, const format &f) {
        u64 v;
        if (nans(a, b, f, &v))
            return v;
        if (a.k == is_infinite || b.k == is_infinite) {
            if (a.k == b.k && a.sign != b.sign)
                return invalid(f);
            return ((a.k == is_infinite ? a : b).sign ? f.sign() : 0) | f.infinity();
        }
        if (a.k == is_zero && b.k == is_zero && a.sign == b.sign)
            return a.sign ? f.sign() : 0;
        number r;
        return sum(a, b, &r) ? give(r.sign, r.m, r.e, f) : zero_by_mode(f);
    }

    u64 multiplied(const number &a, const number &b, const format &f, bool extended) {
        u64 v;
        if (nans(a, b, f, &v))
            return v;
        const u64 s = a.sign != b.sign ? f.sign() : 0;
        if (impossible(a, b))
            return extended ? s | u64{f.exponents() / 2 + 1} << f.fraction : invalid(f);        // 2
        if (a.k == is_infinite || b.k == is_infinite)
            return s | f.infinity();
        const number r = product(a, b);
        return r.k == is_zero ? s : give(r.sign, r.m, r.e, f);
    }

    u64 divided(const number &a, const number &b, const format &f) {
        u64 v;
        if (nans(a, b, f, &v))
            return v;
        if (a.k == b.k && a.k != is_finite)
            return invalid(f);
        const u64 s = a.sign != b.sign ? f.sign() : 0;
        if (a.k == is_infinite || b.k == is_zero) {
            if (a.k != is_infinite)
                raised |= fpsr_dzc;
            return s | f.infinity();
        }
        if (a.k == is_zero || b.k == is_infinite)
            return s;
        const u64 y = u64(b.m) << (62 - top(b.m));
        u64 x = u64(a.m) << (61 - top(a.m)), q = 0;
        for (u32 k = 0; k < 62; k++) {
            x <<= 1, q <<= 1;                            // x is below y, and y below 2^63
            if (x >= y)
                x -= y, q |= 1;
        }
        const s32 e = a.e - s32(61 - top(a.m)) - (b.e - s32(62 - top(b.m))) - 62;
        return give(a.sign != b.sign, u128(q) << 1 | (x != 0), e - 1, f);
    }

    u64 rooted(const number &a, const format &f) {
        if (a.nan())
            return nan(a, f);
        if (a.k == is_zero)
            return a.sign ? f.sign() : 0;
        if (a.sign)
            return invalid(f);
        if (a.k == is_infinite)
            return f.infinity();
        u32 up = 124 - top(a.m);
        up += (a.e - s32(up)) & 1;                       // the exponent becomes even
        const u128 m = a.m << up;
        u64 r = 0;
        for (s32 k = 62; k >= 0; k--) {
            const u64 t = r | u64{1} << k;
            if (u128(t) * t <= m)
                r = t;
        }
        return give(false, u128(r) << 1 | (u128(r) * r != m), (a.e - s32(up)) / 2 - 1, f);
    }

    // "FPMax", "FPMaxNum" and the least ones
    u64 chosen(u64 x, u64 y, const format &f, bool most, bool numbers) {
        number a = take(x, f), b = take(y, f);
        if (numbers && (a.k == is_quiet) != (b.k == is_quiet)) {         // the other one is taken
            number &gone = a.k == is_quiet ? a : b;
            gone = {is_infinite, most, 0, 0, 0};
        }
        u64 v;
        if (nans(a, b, f, &v))
            return v;
        const s32 c = compared(a, b);
        if (a.k == is_zero && b.k == is_zero)
            return (most ? a.sign && b.sign : a.sign || b.sign) ? f.sign() : 0;
        const number &n = (most ? c > 0 : c < 0) ? a : b;
        const u64 s = n.sign ? f.sign() : 0;
        return n.k == is_infinite ? s | f.infinity() : n.k == is_zero ? s : give(n.sign, n.m, n.e, f);
    }

    static s32 compared(const number &a, const number &b) {              // -1, 0, 1; no NaN
        auto size = [](const number &x, const number &y) -> s32 {
            if (x.k != y.k)
                return x.k < y.k ? -1 : 1;
            if (x.k != is_finite)
                return 0;
            const s32 p = s32(top(x.m)) + x.e, q = s32(top(y.m)) + y.e;
            if (p != q)
                return p < q ? -1 : 1;
            const u128 m = x.m << (125 - top(x.m)), n = y.m << (125 - top(y.m));
            return m < n ? -1 : m > n;
        };
        if (a.k == is_zero && b.k == is_zero)
            return 0;
        const bool below = a.k != is_zero && a.sign, other = b.k != is_zero && b.sign;
        if (below != other)
            return below ? -1 : 1;
        return below ? size(b, a) : size(a, b);
    }

    bool holds(operation op, const number &a, const number &b) {
        if (a.nan() || b.nan()) {
            if (op != equal || a.k == is_signaling || b.k == is_signaling)
                raised |= fpsr_ioc;
            return false;
        }
        const s32 c = compared(a, b);
        return op == equal ? !c : op == at_least ? c >= 0 : c > 0;
    }
    u64 nzcv(const number &a, const number &b, bool loud) {
        if (a.nan() || b.nan()) {
            if (loud || a.k == is_signaling || b.k == is_signaling)
                raised |= fpsr_ioc;
            return u64{3} << at_v;
        }
        const s32 c = compared(a, b);
        return !c ? u64{3} << at_c : c < 0 ? u64{1} << at_n : u64{1} << at_c;
    }

    // `a` is the addend; also the steps of the estimates, whose addend and factor are the instruction's
    u64 fused_sum(const number &a, const number &b, const number &c, const format &f, u32 halve = 0) {
        const number p = product(b, c);
        if (a.k == is_zero && p.k == is_zero && a.sign == p.sign)
            return a.sign ? f.sign() : 0;
        number r;
        return sum(a, p, &r) ? give(r.sign, r.m, r.e - s32(halve), f) : zero_by_mode(f);
    }
    // "FPMulAdd", "FPMulAddH"; b and c have the format g
    u64 fused_add(const number &a, const number &b, const number &c, const format &f, const format &g) {
        if (a.k == is_quiet && impossible(b, c))
            return invalid(f);
        for (u32 k = is_signaling; k >= is_quiet; k--) {
            if (a.k == k)
                return nan(a, f);
            if (b.k == k || c.k == k) {
                const u64 v = nan(b.k == k ? b : c, g);
                return g.bits == f.bits ? v : converted_nan(v, g, f);
            }
        }
        const bool sign = b.sign != c.sign, large = b.k == is_infinite || c.k == is_infinite;
        if (impossible(b, c) || (a.k == is_infinite && large && a.sign != sign))
            return invalid(f);
        if (a.k == is_infinite || large)
            return ((a.k == is_infinite ? a.sign : sign) ? f.sign() : 0) | f.infinity();
        return fused_sum(a, b, c, f);
    }
    u64 step(u64 x, u64 y, const format &f, bool of_root) {              // "FPRecipStepFused", "FPRSqrtStepFused"
        const number a = take(x ^ f.sign(), f), b = take(y, f);
        u64 v;
        if (nans(a, b, f, &v))
            return v;
        const u64 one = u64{f.exponents() / 2} << f.fraction;
        if (impossible(a, b))
            return of_root ? one | f.quiet() : one + (u64{1} << f.fraction);               // 1.5, 2
        if (a.k == is_infinite || b.k == is_infinite)
            return (a.sign != b.sign ? f.sign() : 0) | f.infinity();
        const number start{is_finite, false, 0, of_root ? 3u : 2u, 0};
        return fused_sum(start, a, b, f, of_root);
    }

    static u64 converted_nan(u64 v, const format &from, const format &to) {               // "FPConvertNaN"
        const u64 part = (v & (from.quiet() - 1)) << (52 - from.fraction);
        return (v & from.sign() ? to.sign() : 0) | to.default_nan() | part >> (52 - to.fraction);
    }
    u64 converted(u64 v, const format &from, const format &to, rounding r) {
        const number n = take(v, from, true);
        const u64 s = n.sign ? to.sign() : 0;
        const bool alternative = to.bits == 16 && fpcr & fpcr_ahp;
        if (n.nan()) {
            if (n.k == is_signaling || alternative)
                raised |= fpsr_ioc;
            return alternative ? s : fpcr & fpcr_dn ? to.default_nan() : converted_nan(v, from, to);
        }
        if (n.k == is_infinite) {
            if (!alternative)
                return s | to.infinity();
            raised |= fpsr_ioc;
            return s | (to.sign() - 1);
        }
        return n.k == is_zero ? s : give(n.sign, n.m, n.e, to, r, true);
    }

    // The whole number nearest to |n| by the rule; what is left out as in give()
    static u128 integral(const number &n, rounding r, bool *inexact) {
        if (n.k != is_finite) {
            *inexact = false;
            return 0;
        }
        if (n.e >= 0) {
            *inexact = false;
            return n.e + s32(top(n.m)) > 120 ? u128{1} << 121 : n.m << n.e;
        }
        const u32 down = u32(-n.e);
        const bool far = down > 127;
        const u128 whole = far ? 0 : n.m >> down, left = far ? n.m : n.m & ((u128{1} << down) - 1), half = far ? ~u128{0} : u128{1} << (down - 1);
        *inexact = left != 0;
        bool up = false;
        switch (r) {
        case nearest_even: up = left > half || (left == half && whole & 1); break;
        case nearest_away: up = left >= half; break;
        case upward: up = left && !n.sign; break;
        case downward: up = left && n.sign; break;
        default: break;
        }
        return whole + up;
    }
    u64 rounded(u64 v, const format &f, rounding r, bool exactly) {      // "FPRoundInt"
        const number n = take(v, f);
        if (n.nan())
            return nan(n, f);
        const u64 s = n.sign ? f.sign() : 0;
        if (n.k == is_infinite)
            return s | f.infinity();
        if (n.k == is_finite && n.e >= 0)
            return n.bits;
        bool inexact;
        const u128 whole = integral(n, r, &inexact);
        if (inexact && exactly)
            raised |= fpsr_ixc;
        const u64 before = raised, result = whole ? give(n.sign, whole, 0, f, to_zero) : s;
        raised = before;
        return result;
    }
    u64 rounded_to(u64 v, const format &f, rounding r, u32 size) {       // "FPRoundIntN"
        const number n = take(v, f);
        const u64 s = n.sign ? f.sign() : 0, outside = f.sign() | u64{f.exponents() / 2 + size - 1} << f.fraction;
        bool inexact = false;
        const u128 whole = integral(n, r, &inexact), most = u128{1} << (size - 1);
        if (n.k >= is_infinite || whole > (n.sign ? most : most - 1)) {
            raised |= fpsr_ioc;
            return outside;
        }
        if (inexact)
            raised |= fpsr_ixc;
        return whole ? give(n.sign, whole, 0, f, to_zero) : s;
    }
    u64 integer(u64 v, const format &f, u32 bits, u32 fraction_bits, bool is_unsigned, rounding r) {      // "FPToFixed"
        number n = take(v, f);
        const u64 all = bits == 64 ? ~u64{0} : (u64{1} << bits) - 1, top_of = u64{1} << (bits - 1);
        if (n.nan())
            return invalid(f), 0;
        n.e += s32(fraction_bits);
        bool inexact = false;
        const u128 whole = n.k == is_infinite ? u128{1} << 121 : integral(n, r, &inexact);
        const u128 most = is_unsigned ? n.sign ? 0 : u128{all} : n.sign ? u128{top_of} : u128{top_of} - 1;
        if (whole > most) {
            raised |= fpsr_ioc;
            return is_unsigned ? n.sign ? 0 : all : n.sign ? top_of : top_of - 1;
        }
        if (inexact)
            raised |= fpsr_ixc;
        return (n.sign ? u64{0} - u64(whole) : u64(whole)) & all;
    }
    u64 real(u64 v, u32 bits, const format &f, u32 fraction_bits, bool is_unsigned) {      // "FixedToFP"
        const u32 unused = 64 - bits;
        const bool sign = !is_unsigned && v << unused >> 63;
        v = is_unsigned ? v << unused >> unused : u64(s64(v << unused) >> unused);
        return v ? give(sign, sign ? u64{0} - v : v, -s32(fraction_bits), f) : 0;
    }
    u64 javascript(u64 v, bool *z) {     // "FPToFixedJS": modulo 2^32
        const number n = take(v, formats[3]);
        *z = false;
        if (n.nan() || n.k == is_infinite) {
            raised |= fpsr_ioc;
            return 0;
        }
        if (n.k == is_zero) {                            // also a denormal number that was flushed, as the M1 has it; Arm's text has Z 0 there
            *z = !n.sign;
            return 0;
        }
        bool inexact;
        const u128 whole = integral(n, to_zero, &inexact);
        const u32 low = n.e >= 32 ? 0 : n.e > 0 ? u32(u64(n.m)) << n.e : u32(whole);
        if (whole > (n.sign ? u64{1} << 31 : (u64{1} << 31) - 1))
            raised |= fpsr_ioc;
        else if (inexact)
            raised |= fpsr_ixc;
        else
            *z = whole || !n.sign;
        return n.sign ? u32{0} - low : low;
    }

    u64 reciprocal_of(u64 v, const format &f) {          // "FPRecipEstimate"
        const number n = take(v, f);
        if (n.nan())
            return nan(n, f);
        const u64 s = n.sign ? f.sign() : 0;
        if (n.k == is_infinite)
            return s;
        if (n.k == is_zero) {
            raised |= fpsr_dzc;
            return s | f.infinity();
        }
        const s32 exponent = s32(top(n.m)) + n.e, least = least_exponent(f);
        if (exponent < least - 2) {
            raised |= fpsr_ofc | fpsr_ixc;
            const bool to_infinity = mode == nearest_even || (mode == upward && !n.sign) || (mode == downward && n.sign);
            return s | (to_infinity ? f.infinity() : f.infinity() - 1);
        }
        if (exponent >= -least && fpcr & (f.bits == 16 ? fpcr_fz16 : fpcr_fz)) {
            flushed = fpsr_ufc;
            return s;
        }
        const u32 scaled = u32(n.m << (125 - top(n.m)) >> 117);           // 256 to 511
        const u32 estimate = (0x80000 / (2 * scaled + 1) + 1) / 2 & 0xFF;
        u64 part = u64{estimate} << (f.fraction - 8);
        s32 biased = -exponent - least;
        if (biased <= 0) {
            part = (part | u64{1} << f.fraction) >> (1 - biased);
            biased = 0;
        }
        return s | u64(biased) << f.fraction | part;
    }
    static u32 estimated_root(u32 a) {                   // "RecipSqrtEstimate", a from 128 to 511
        a = a < 256 ? 2 * a + 1 : (a / 2 * 2 + 1) * 2;
        u32 b = 512;
        for (u32 bit = 256; bit; bit /= 2)
            if (u64(a) * (b + bit) * (b + bit) < 1u << 28)
                b += bit;
        return (b + 1) / 2;
    }
    u64 reciprocal_root_of(u64 v, const format &f) {     // "FPRSqrtEstimate"
        const number n = take(v, f);
        if (n.nan())
            return nan(n, f);
        if (n.k == is_zero) {
            raised |= fpsr_dzc;
            return (n.sign ? f.sign() : 0) | f.infinity();
        }
        if (n.sign)
            return invalid(f);
        if (n.k == is_infinite)
            return 0;
        const s32 exponent = s32(top(n.m)) + n.e;
        const u32 scaled = u32(n.m << (125 - top(n.m)) >> 117);
        const u32 estimate = estimated_root(exponent & 1 ? scaled : scaled / 2);
        const s32 biased = (2 * (1 - least_exponent(f)) - 1 - exponent) >> 1;
        return u64(biased) << f.fraction | u64{estimate & 0xFF} << (f.fraction - 8);
    }
    u64 reciprocal_exponent_of(u64 v, const format &f) { // "FPRecpX"
        const number n = take(v, f);
        if (n.nan())
            return nan(n, f);
        const u64 exponent = n.bits & f.infinity();
        return (n.bits & f.sign()) | (exponent ? ~exponent & f.infinity() : f.infinity() - (u64{1} << f.fraction));
    }

    u64 two(operation op, u64 x, u64 y, const format &f, bool loud = false) {
        switch (op) {
        case add: return added(take(x, f), take(y, f), f);
        case sub:
        case difference: {
            const number a = take(x, f);
            number b = take(y, f);
            u64 v;
            if (!nans(a, b, f, &v)) {                // a NaN keeps its sign, or loses it afterwards
                b.sign = !b.sign;
                v = added(a, b, f);
            }
            return op == difference ? v & ~f.sign() : v;
        }
        case mul: return multiplied(take(x, f), take(y, f), f, false);
        case negated_mul: return multiplied(take(x, f), take(y, f), f, false) ^ f.sign();
        case mul_extended: return multiplied(take(x, f), take(y, f), f, true);
        case div: return divided(take(x, f), take(y, f), f);
        case max: return chosen(x, y, f, true, false);
        case min: return chosen(x, y, f, false, false);
        case max_number: return chosen(x, y, f, true, true);
        case min_number: return chosen(x, y, f, false, true);
        case reciprocal_step: return step(x, y, f, false);
        case root_step: return step(x, y, f, true);
        case absolute_at_least:
        case absolute_greater:
            x &= ~f.sign(), y &= ~f.sign();
            op = op == absolute_greater ? greater : at_least;
            [[fallthrough]];
        case equal:
        case at_least:
        case greater: return holds(op, take(x, f), take(y, f)) ? f.all() : 0;
        case flags: return nzcv(take(x, f), take(y, f), loud);
        default: return 0;
        }
    }
};

// Lanes of a register, the lowest first.
u64 lane_of(const u64 *v, u32 log, u32 n) { return v[n << log >> 3] >> 8 * ((n << log) & 7) & formats[log].all(); }
void put_lane(u64 *v, u32 log, u32 n, u64 x) {
    const u32 at = 8 * ((n << log) & 7);
    u64 &half = v[n << log >> 3];
    half = (half & ~(formats[log].all() << at)) | (x & formats[log].all()) << at;
}

// Integers that saturate, lanes of 8 << log bits; true when it did.
bool shifted(u64 &v, s8 by, u32 log, bool is_unsigned, bool rounds) {
    const u32 bits = 8u << log;
    const s128 n = is_unsigned ? s128(v) : s128(s64(v << (64 - bits)) >> (64 - bits));
    const s128 most = is_unsigned ? s128(formats[log].all()) : s128(formats[log].all() >> 1), least = is_unsigned ? 0 : -most - 1;
    s128 r;
    if (by >= 0) {
        r = !n ? 0 : by >= s32(bits) ? (n < 0 ? least - 1 : most + 1) : s128(u128(n) << by);
    } else {
        const u32 down = u32(-by);
        r = down > 100 ? (n < 0 && !rounds ? -1 : 0) : (rounds ? n + (s128{1} << (down - 1)) : n) >> down;
    }
    v = u64(r > most ? most : r < least ? least : r);
    return r > most || r < least;
}
bool doubled_high(u64 &d, u64 a, u64 b, u32 log, bool subtracts) {        // sqrdmlah, sqrdmlsh
    const u32 bits = 8u << log;
    auto number = [&](u64 v) { return s128(s64(v << (64 - bits)) >> (64 - bits)); };
    const s128 p = number(a) * number(b) * 2, r = (number(d) * (s128{1} << bits) + (subtracts ? -p : p) + (s128{1} << (bits - 1))) >> bits;
    const s128 most = (s128{1} << (bits - 1)) - 1, least = -most - 1;
    d = u64(r > most ? most : r < least ? least : r);
    return r > most || r < least;
}

u64 float_flags(u64 fpscr, u64 vscr) {
    return (fpscr & 0x20000000 ? fpsr_ioc : 0) | (fpscr & 0x04000000 ? fpsr_dzc : 0) | (fpscr & 0x10000000 ? fpsr_ofc : 0) | (fpscr & 0x08000000 ? fpsr_ufc : 0) |
           (fpscr & 0x02000000 ? fpsr_ixc : 0) | (vscr & 1 ? fpsr_qc : 0);
}

void enter(state *s) {
    s->unusual = s->fpcr & fpcr_unusual;
    const u64 fpcr = s->fpcr;
    // FPSCR: RN alone; VSCR: 0, so that vector instructions keep denormal numbers
    static constexpr u8 turned_mode[] = {0, 2, 3, 1};    // RMode: nearest, up, down, zero; RN: nearest, zero, up, down
    asm volatile("mtfsf 255,%0" : : "d"(__builtin_bit_cast(double, u64{turned_mode[fpcr >> 22 & 3]})));
    const __vector unsigned int none = {0, 0, 0, 0};
    asm volatile("mtvscr %0" : : "v"(none));
}

u64 host_vscr() {
    __vector unsigned int v;
    asm volatile("mfvscr %0" : "=v"(v));
    return little_host ? v[0] : v[3];
}

}  // namespace

extern "C" {

u64 p18_arm64_fpsr_of(u64 fpsr, u64 fpscr, u64 vscr) { return fpsr | float_flags(fpscr, vscr); }

u64 p18_arm64_read_fpsr(state *s) {
    double fpscr;
    asm volatile("mffs %0" : "=d"(fpscr));
    return s->fpsr | float_flags(__builtin_bit_cast(u64, fpscr), host_vscr());
}

void p18_arm64_enter_floats(state *s) { enter(s); }

void p18_arm64_write_fpsr(state *s, u64 v) {
    s->fpsr = v & fpsr_kept;
    enter(s);
}

void p18_arm64_write_fpcr(state *s, u64 v) {
    s->fpsr = p18_arm64_read_fpsr(s);
    s->fpcr = v & fpcr_kept;
    enter(s);
}

u64 p18_arm64_exact(state *s, u64 what) {
    const request r = unpack(what);
    const format &f = formats[r.lane], &g = formats[r.other];
    unit u(s->fpcr);
    const rounding round = r.round == by_mode ? u.mode : r.round;
    const u32 lanes = r.scalar ? 1 : (r.whole ? 16u : 8u) >> r.lane;
    const u64 *n = s->v[r.rn], *m = s->v[r.rm], *a = s->v[r.ra];
    u64 out[2] = {0, 0}, given = 0;
    bool saturated = false, vector = true;

    auto first = [&](u32 k) { return lane_of(n, r.lane, k); };
    auto second = [&](u32 k) { return r.with_zero ? u64{0} : lane_of(m, r.lane, r.by_element ? r.element : k); };

    switch (r.op) {
    case add: case sub: case mul: case div: case max: case min: case max_number: case min_number: case negated_mul: case mul_extended:
    case difference: case reciprocal_step: case root_step: case equal: case at_least: case greater: case absolute_at_least: case absolute_greater:
        if (r.across) {                                  // "FPReduce": the lower half's with the upper half's
            u64 all[8];
            for (u32 k = 0; k < lanes; k++)
                all[k] = first(k);
            for (u32 left = lanes; left > 1; left /= 2)
                for (u32 k = 0; k < left / 2; k++)
                    all[k] = u.two(r.op, all[2 * k], all[2 * k + 1], f);
            out[0] = all[0];
        } else if (r.pairs && r.scalar) {
            out[0] = u.two(r.op, first(0), first(1), f);
        } else if (r.pairs) {
            for (u32 k = 0; k < lanes; k++) {
                const u64 *from = k < lanes / 2 ? n : m;
                const u32 at = 2 * (k % (lanes / 2));
                put_lane(out, r.lane, k, u.two(r.op, lane_of(from, r.lane, at), lane_of(from, r.lane, at + 1), f));
            }
        } else {
            for (u32 k = 0; k < lanes; k++)
                put_lane(out, r.lane, k, r.turned ? u.two(r.op, second(k), first(k), f) : u.two(r.op, first(k), second(k), f));
        }
        break;
    case flags:
        given = u.two(flags, first(0), second(0), f, r.loud);
        vector = false;
        break;
    case fused:
        for (u32 k = 0; k < lanes; k++) {
            const u64 x = first(k) ^ (r.negate_product ? f.sign() : 0), z = lane_of(a, r.lane, k) ^ (r.negate_addend ? f.sign() : 0);
            const number c = u.take(z, f), p = u.take(x, f), q = u.take(second(k), f);
            put_lane(out, r.lane, k, u.fused_add(c, p, q, f, f));
        }
        break;
    case fused_long: {                                   // two halves and a float; `upper`: the second half of what is used
        const u32 count = r.whole ? 4 : 2;
        for (u32 k = 0; k < count; k++) {
            const u32 at = k + (r.upper ? count : 0);
            const number c = u.take(lane_of(a, 2, k), formats[2]), p = u.take(lane_of(n, 1, at) ^ (r.negate_product ? 0x8000 : 0), formats[1]),
                         q = u.take(lane_of(m, 1, r.by_element ? r.element : at), formats[1]);
            put_lane(out, 2, k, u.fused_add(c, p, q, formats[2], formats[1]));
        }
        break;
    }
    case complex_add:                                    // rotation 1: a quarter, 3: three quarters
        for (u32 k = 0; k < lanes; k += 2) {
            const u64 real = lane_of(m, r.lane, k), imaginary = lane_of(m, r.lane, k + 1);
            put_lane(out, r.lane, k, u.two(add, first(k), r.rotation == 1 ? imaginary ^ f.sign() : imaginary, f));
            put_lane(out, r.lane, k + 1, u.two(add, first(k + 1), r.rotation == 1 ? real : real ^ f.sign(), f));
        }
        break;
    case complex_fused:
        for (u32 k = 0; k < lanes; k++) {
            const u32 pair = k & ~1u, of = r.by_element ? 2 * r.element : pair, odd = k & 1;
            const u64 x = lane_of(n, r.lane, pair + (r.rotation & 1));
            u64 y = lane_of(m, r.lane, of + (odd ^ (r.rotation & 1)));
            if (odd ? r.rotation >= 2 : r.rotation == 1 || r.rotation == 2)
                y ^= f.sign();
            const number c = u.take(lane_of(a, r.lane, k), f), p = u.take(x, f), q = u.take(y, f);
            put_lane(out, r.lane, k, u.fused_add(c, p, q, f, f));
        }
        break;
    case root: case round_integral: case round_32: case round_64: case reciprocal: case reciprocal_root: case reciprocal_exponent:
        for (u32 k = 0; k < lanes; k++) {
            const u64 x = first(k);
            u64 v;
            switch (r.op) {
            case root: v = u.rooted(u.take(x, f), f); break;
            case round_integral: v = u.rounded(x, f, round, r.loud); break;
            case round_32: v = u.rounded_to(x, f, round, 32); break;
            case round_64: v = u.rounded_to(x, f, round, 64); break;
            case reciprocal: v = u.reciprocal_of(x, f); break;
            case reciprocal_root: v = u.reciprocal_root_of(x, f); break;
            default: v = u.reciprocal_exponent_of(x, f);
            }
            put_lane(out, r.lane, k, v);
        }
        break;
    case convert: {                                      // from `lane` to `other`; `upper`: the narrow lanes are those of the upper half
        const bool narrows = r.other < r.lane;
        const u32 count = r.scalar ? 1 : 16u >> (narrows ? r.lane : r.other), at = r.upper ? count : 0;
        if (narrows && r.upper)
            out[0] = s->v[r.rd][0];
        for (u32 k = 0; k < count; k++)
            put_lane(out, r.other, k + (narrows ? at : 0), u.converted(lane_of(n, r.lane, k + (narrows ? 0 : at)), f, g, round));
        break;
    }
    case to_integer:                                     // to `other` bytes in a general register, else to the lane
        if (r.general) {
            given = u.integer(first(0), f, 8u << r.other, r.fraction_bits, r.is_unsigned, round);
            vector = false;
        } else {
            for (u32 k = 0; k < lanes; k++)
                put_lane(out, r.lane, k, u.integer(first(k), f, f.bits, r.fraction_bits, r.is_unsigned, round));
        }
        break;
    case from_integer:                                   // the general register comes in rn, 31 being 0
        if (r.general)
            out[0] = u.real(r.rn == 31 ? 0 : s->x[r.rn], 8u << r.other, f, r.fraction_bits, r.is_unsigned);
        else
            for (u32 k = 0; k < lanes; k++)
                put_lane(out, r.lane, k, u.real(first(k), f.bits, f, r.fraction_bits, r.is_unsigned));
        break;
    case to_javascript: {                                // Z in bit 32
        bool z;
        given = u.javascript(first(0), &z);
        given |= u64{z} << 32;
        vector = false;
        break;
    }

    case shift_left:
    case shift_left_rounded:
        for (u32 k = 0; k < lanes; k++) {
            u64 v = first(k);
            saturated |= shifted(v, s8(second(k)), r.lane, r.is_unsigned, r.op == shift_left_rounded);
            put_lane(out, r.lane, k, v);
        }
        break;
    case doubled_high_add:
    case doubled_high_subtract:
        for (u32 k = 0; k < lanes; k++) {
            u64 v = lane_of(s->v[r.rd], r.lane, k);
            saturated |= doubled_high(v, first(k), second(k), r.lane, r.op == doubled_high_subtract);
            put_lane(out, r.lane, k, v);
        }
        break;
    case reciprocal_integer:                             // "UnsignedRecipEstimate", "UnsignedRSqrtEstimate"
    case reciprocal_root_integer:
        for (u32 k = 0; k < lanes; k++) {
            const u32 x = u32(first(k));
            u32 v = ~0u;
            if (r.op == reciprocal_integer && x >> 31)
                v = (0x80000 / (2 * (x >> 23) + 1) + 1) / 2 << 23;
            else if (r.op == reciprocal_root_integer && x >> 30)
                v = unit::estimated_root(x >> 23) << 23;
            put_lane(out, 2, k, v);
        }
        break;
    }
    if (const u64 traps = u.raised & s->fpcr >> 8 & 0x9F)
        p18_drop_stack(reinterpret_cast<p18::state *>(s), p18_arm64_trap(s, u64(trap::floating), traps));
    s->fpsr |= u.raised | u.flushed | (saturated ? fpsr_qc : 0);
    if (vector)
        s->v[r.rd][0] = out[0], s->v[r.rd][1] = out[1];
    return given;
}

}  // extern "C"

}  // namespace p18::arm64
