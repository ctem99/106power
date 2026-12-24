// SSE conversions by x86's rules to the last bit, for what lift/sse_cvt.cpp does not do inline: other modes of MXCSR, numbers
// that do not fit, denormal numbers and tiny results. In integers throughout: FPSCR is not touched.
// Page numbers are those of the PDF of Intel's combined manual, 325462.
#include "sse_cvt.h"

#include "sse_number.h"

namespace p18 {
namespace {

// v / 2^by to an integer; `rule` as in MXCSR.RC: nearest or even, down, up, toward zero.
struct quotient {
    u64 value;
    bool inexact;
};
quotient divided(bool negative, u64 v, u32 by, u32 rule) {
    if (!by)
        return {v, false};
    const u64 whole = by < 64 ? v >> by : 0, rest = by < 64 ? v << (64 - by) : by == 64 ? v : v != 0, half = u64{1} << 63;
    const bool more = rule == 0 ? rest > half || (rest == half && whole & 1) : rule != 3 && negative == (rule == 1) && rest;
    return {whole + more, rest != 0};
}

// v * 2^power in T's format, v not 0
template <class T> answer rounded(bool negative, u64 v, s64 power, u64 mxcsr) {
    using n = number<T>;
    constexpr s64 bias = s64(n::infinity >> n::fraction) / 2;
    const u32 rule = mxcsr >> 13 & 3, zeros = u32(__builtin_clzll(v)), extra = 64 - n::precision;
    const T sign = negative ? n::sign : 0;
    v <<= zeros;
    s64 exponent = power + 63 - s64(zeros) + bias;       // of the first digit, as the format has it
    const quotient q = divided(negative, v, extra, rule);
    const u64 inexact = q.inexact ? mxcsr_pe : 0;
    const s64 whole = exponent + s64(q.value >> n::precision);       // rounding may give one digit more
    if (whole < 1) {                                     // "non-zero and tiny" with an exponent without bounds, p. 113
        if (!(mxcsr & mxcsr_ue << 7))
            return {0, 0, mxcsr_ue | inexact};
        if (mxcsr & mxcsr_ftz)
            return {sign, 0, mxcsr_ue | mxcsr_pe};
        const quotient less = divided(negative, v, extra + u32(1 - exponent), rule);
        return {T(sign | T(less.value)), 0, less.inexact ? mxcsr_ue | mxcsr_pe : 0};
    }
    if (whole >= 2 * bias + 1) {
        if (!(mxcsr & mxcsr_oe << 7))
            return {0, 0, mxcsr_oe | inexact};
        const bool away = rule == 0 || (rule != 3 && negative == (rule == 1));
        return {T(sign | T(n::infinity - !away)), 0, mxcsr_oe | mxcsr_pe};
    }
    // the first digit adds 1 to the exponent, and so does the one more
    return {T(sign | T((T(exponent - 1) << n::fraction) + T(q.value))), 0, inexact};
}

// "the indefinite integer value", the least number there is, for a NaN and what does not fit, p. 929, 946
template <class T> answer to_integer(T v, u32 bits, u32 rule) {
    using n = number<T>;
    constexpr s64 bias = s64(n::infinity >> n::fraction) / 2;
    const bool negative = v & n::sign;
    const answer invalid{u64{1} << (bits - 1), mxcsr_ie, 0};
    const s64 power = s64(n::exponent(v) ? n::exponent(v) : 1) - bias - s64(n::fraction);
    if (power > 63 - s64(n::fraction))                   // from 2^64 on; NaN and infinity among them
        return invalid;
    const quotient q = power < 0 ? divided(negative, n::significand(v), u32(-power), rule)
                                 : quotient{u64{n::significand(v)} << power, false};
    if (q.value > (u64{1} << (bits - 1)) - !negative)
        return invalid;
    return {negative ? 0 - q.value : q.value, 0, q.inexact ? mxcsr_pe : 0};
}

template <class T> answer from_integer(s64 v, u64 mxcsr) {
    return v ? rounded<T>(v < 0, v < 0 ? 0 - u64(v) : u64(v), 0, mxcsr) : answer{0, 0, 0};
}

// Between the two formats. A NaN is made quiet, p. 107; it keeps its sign and, as the
// processors have it, the first digits of its fraction.
template <class T, class F> answer to_format(F v, u64 mxcsr) {
    using n = number<F>;
    using m = number<T>;
    constexpr s64 bias = s64(n::infinity >> n::fraction) / 2;
    const bool negative = v & n::sign;
    const T sign = negative ? m::sign : 0;
    if (n::size(v) >= n::infinity) {
        const F digits = v & (n::least_normal - 1);
        const T kept = m::fraction > n::fraction ? T(T(digits) << (m::fraction - n::fraction) % m::bits)
                                                 : T(digits >> (n::fraction - m::fraction) % n::bits);
        return {T(sign | m::infinity | kept | (digits ? m::quiet : T(0))), n::signaling(v) ? mxcsr_ie : 0, 0};
    }
    if (!n::size(v))
        return {sign, 0, 0};
    answer r = rounded<T>(negative, n::significand(v), s64(n::exponent(v) ? n::exponent(v) : 1) - bias - s64(n::fraction), mxcsr);
    r.before = n::denormal(v) ? mxcsr_de : 0;
    return r;
}

template <class F> answer convert(u64 what, F v, u64 mxcsr) {
    if (what & cvt_from_integer) {
        const s64 number = sizeof(F) == 4 ? s64(int(v)) : s64(v);
        return what & cvt_to_double ? from_integer<u64>(number, mxcsr) : from_integer<u32>(number, mxcsr);
    }
    if (mxcsr & mxcsr_daz)
        v = without_denormal(v);
    if (what & cvt_to_integer)
        return to_integer<F>(v, what & cvt_to_double ? 64 : 32, what & cvt_truncate ? 3 : mxcsr >> 13 & 3);
    return what & cvt_to_double ? to_format<u64>(v, mxcsr) : to_format<u32>(v, mxcsr);
}

}  // namespace

// `what`: sse_conversion. The flags go to state::mxcsr, with mxcsr_raise when #XM is due.
extern "C" xmm p18_sse_convert(state *s, u64 what, xmm v) {
    const bool from_wide = what & cvt_from_double, to_wide = what & cvt_to_double, narrow = !from_wide && !to_wide;
    __vector unsigned int words = (__vector unsigned int)v;
    u64 before = 0, after = 0;
    for (u32 k = 0; k < (narrow ? 4 : 2); k++) {
        answer one;
        if (narrow) {
            one = convert<u32>(what, words[k], s->mxcsr);
            words[k] = u32(one.value);
        } else {
            one = from_wide ? convert<u64>(what, v[k], s->mxcsr) : convert<u32>(what, u32(v[k] >> 32), s->mxcsr);
            v[k] = to_wide ? one.value : one.value << 32;
        }
        before |= one.before;
        after |= one.after;
        if (what & cvt_scalar) {
            words = {words[0], words[0], words[0], words[0]}, v = {v[0], v[0]};
            break;
        }
    }
    report(s, before, after);
    return narrow ? (xmm)words : v;
}

}  // namespace p18
