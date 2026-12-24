// SSE4 for lift/sse4.cpp: what the string compares find; rounding and the dot products by x86's rules to the last bit, for the
// modes of MXCSR and the numbers that are not done inline.
// Page numbers are those of the PDF of Intel's combined manual, 325462; "ISA" is the Power ISA 2.07B.
#include "sse_number.h"

namespace p18 {

extern "C" xmm p18_sse_exact(state *s, u64 what, xmm a, xmm b);              // routines/sse_fp.cpp

namespace {

using bytes = __vector unsigned char;
using words = __vector unsigned short;

// Comparisons by name: == and > of these types say whether all lanes are so.
bytes equal(bytes a, bytes b) { return (bytes)__builtin_altivec_vcmpequb((__vector char)a, (__vector char)b); }
bytes equal(words a, words b) { return (bytes)__builtin_altivec_vcmpequh((__vector short)a, (__vector short)b); }
bytes above(bytes a, bytes b, bool with_sign) {
    using s = __vector signed char;
    return (bytes)(with_sign ? __builtin_altivec_vcmpgtsb((s)a, (s)b) : __builtin_altivec_vcmpgtub(a, b));
}
bytes above(words a, words b, bool with_sign) {
    using s = __vector signed short;
    return (bytes)(with_sign ? __builtin_altivec_vcmpgtsh((s)a, (s)b) : __builtin_altivec_vcmpgtuh(a, b));
}

// An XMM register's halves: the low one lies on the left (state.h).
u64 half(xmm v, u32 n) { return v[little_host ? 1 - n : n]; }
xmm halves(u64 low, u64 high) { return little_host ? xmm{high, low} : xmm{low, high}; }

// A bit for each lane of a comparison's result, lane 0's the lowest. Byte k of the mask of vbpermq, from the left, names the
// bit, from the left, that comes to bit 15 - k of the left half; above 127 it is 0 (ISA p. 344).
u64 bits_of(bytes v, bool wide) {
    const xmm mask = wide ? halves(0x8080808080808080, 0x4050607000102030) : halves(0x4048505860687078, 0x0008101820283038);
    xmm r;
    asm("vbpermq %0,%1,%2" : "=v"(r) : "v"(v), "v"(mask));
    return half(r, 0);
}

template <class T> struct text;
template <> struct text<bytes> {
    using number = unsigned char;
    static constexpr u32 bits = 8, count = 16;
};
template <> struct text<words> {
    using number = unsigned short;
    static constexpr u32 bits = 16, count = 8;
};

template <class L> L everywhere(xmm v, u64 n) {
    using t = text<L>;
    const typename t::number x = typename t::number(half(v, u32(n / (t::count / 2))) >> n % (t::count / 2) * t::bits);
    return x - L{};
}

// IntRes2, p. 1285 and 1286: `how` is the constant's bits 0 to 5; `in_a` and `in_b` lanes are valid of the first operand and
// of the second, whose lanes the bits stand for.
template <class L> u64 strings(u64 how, xmm a, xmm b, u64 in_a, u64 in_b) {
    using t = text<L>;
    constexpr bool wide = t::bits == 16;
    constexpr u64 every = (u64{1} << t::count) - 1;
    const u64 valid = (u64{1} << in_b) - 1;
    u64 found = 0;
    switch (how >> 2 & 3) {
    case 0: {                                            // equal to any
        bytes any{};
        for (u64 k = 0; k < in_a; k++)
            any |= equal((L)b, everywhere<L>(a, k));
        found = bits_of(any, wide) & valid;
        break;
    }
    case 1: {                                            // within a range; one that lacks its end is none
        bytes none = ~bytes{};
        for (u64 k = 0; k + 1 < in_a; k += 2) {
            const L low = everywhere<L>(a, k), high = everywhere<L>(a, k + 1);
            none &= above(low, (L)b, how & 2) | above((L)b, high, how & 2);
        }
        found = ~bits_of(none, wide) & valid;
        break;
    }
    case 2: {                                            // equal each: beyond the end of both too, of one never
        const u64 of_a = (u64{1} << in_a) - 1;
        found = (bits_of(equal((L)a, (L)b), wide) & valid & of_a) | (every & ~valid & ~of_a);
        break;
    }
    default:                                             // the first operand from there on, as far as the register goes
        found = every;
        for (u64 k = 0; k < in_a; k++)
            found &= (bits_of(equal((L)b, everywhere<L>(a, k)), wide) & valid) >> k | (every & ~(every >> k));
    }
    return how & 0x10 ? found ^ (how & 0x20 ? valid : every) : found;
}

// To an integer in the format, p. 1872: `rule` as in MXCSR.RC
template <class T> answer rounded(T v, u32 rule, bool silent) {
    using n = number<T>;
    constexpr u32 bias = u32(n::infinity >> n::fraction) / 2;
    if (n::nan(v))
        return {T(v | n::quiet), n::signaling(v) ? mxcsr_ie : 0, 0};
    const u32 exponent = n::exponent(v);
    if (!n::size(v) || exponent >= bias + n::fraction)
        return {v, 0, 0};
    const bool negative = v & n::sign, away = rule == (negative ? 1 : 2);
    const u64 found = silent ? 0 : mxcsr_pe;
    if (exponent < bias) {                               // below 1
        const bool one = rule == 0 ? n::size(v) > T(bias - 1) << n::fraction : away;
        return {T((v & n::sign) | (one ? T(bias) << n::fraction : T(0))), 0, found};
    }
    const T unit = T(1) << (n::fraction - (exponent - bias)), rest = v & (unit - 1), whole = v - rest;
    if (!rest)
        return {v, 0, 0};
    // the last digit of 1 is the exponent's lowest bit, which is 1 as the bias is odd
    const bool more = rule == 0 ? rest > unit / 2 || (rest == unit / 2 && whole & unit) : away;
    return {T(whole + (more ? unit : T(0))), 0, found};
}

template <class T> xmm rounded(state *s, u64 how, xmm v) {
    auto lanes = (typename format<T>::lanes)v;
    u64 before = 0, after = 0;
    for (u32 k = 0; k < format<T>::count; k++) {
        const T x = lanes[k];
        const answer one = rounded<T>(s->mxcsr & mxcsr_daz ? without_denormal(x) : x,
                                      u32(how & 4 ? s->mxcsr >> 13 : how) & 3, how & 8);
        lanes[k] = T(one.value);
        before |= one.before;
        after |= one.after;
    }
    report(s, before, after);
    return (xmm)lanes;
}

// One operation of a dot product: "Exceptions are determined separately for each add and multiply operation, in the order of
// their execution", p. 985
template <class T> T step(state *s, u64 operation, T a, T b) {
    using lanes = typename format<T>::lanes;
    return ((lanes)p18_sse_exact(s, operation | format<T>::wide | sse_scalar, (xmm)(a - lanes{}), (xmm)(b - lanes{})))[0];
}

// "If unmasked exception reported, execute exception handler" stands after the products and after each sum, p. 982 and 984: no
// operation follows there
template <class T> xmm dot(state *s, xmm first, xmm second) {
    using lanes = typename format<T>::lanes;
    constexpr u32 count = format<T>::count, turn = little_host ? count / 2 : count / 2 - 1;      // where lane k lies
    lanes a = (lanes)first, b = (lanes)second;
    T v[count];
    for (u32 k = 0; k < count; k++)
        v[k] = step<T>(s, sse_mul, a[k ^ turn], b[k ^ turn]);
    for (u32 n = count; n > 1; n /= 2)
        for (u32 k = 0; k < n && !(s->mxcsr & mxcsr_raise); k += 2)
            v[k / 2] = step<T>(s, sse_add, v[k], v[k + 1]);
    return (xmm)(v[0] - lanes{});
}

}  // namespace

extern "C" {

// The lanes before the first that is 0
u64 p18_sse_length(u64 wide, xmm v) {
    const u64 zeros = wide ? bits_of(equal((words)v, words{}), true) | 0x100 : bits_of(equal((bytes)v, bytes{}), false) | 0x10000;
    return u64(__builtin_ctzll(zeros));
}

u64 p18_sse_strings(u64 how, xmm a, xmm b, u64 in_a, u64 in_b) {
    return how & 1 ? strings<words>(how, a, b, in_a, in_b) : strings<bytes>(how, a, b, in_a, in_b);
}

// `how`: the constant's bits 0 to 3, with sse_double for doubles. The flags of these two go to state::mxcsr, with mxcsr_raise
// when #XM is due.
xmm p18_sse_round(state *s, u64 how, xmm v) { return how & sse_double ? rounded<u64>(s, how, v) : rounded<u32>(s, how, v); }

// The sum of the products, in all lanes; lanes that are not to count are +0 in both operands.
xmm p18_sse_dot(state *s, u64 what, xmm a, xmm b) { return what & sse_double ? dot<u64>(s, a, b) : dot<u32>(s, a, b); }

}  // extern "C"

}  // namespace p18
