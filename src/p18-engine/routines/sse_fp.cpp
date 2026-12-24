// SSE floating point by x86's rules to the last bit, for what lift/sse_fp.cpp does not do inline: every mode but the
// ordinary one, operands that are denormal or NaN, results that are tiny or a new NaN. Also MXCSR in and out of FPSCR.
// Page numbers are those of the PDF of Intel's combined manual, 325462; "ISA" is the Power ISA 2.07B.
#include "sse_fp.h"

#include "routine.h"

namespace p18 {
namespace {

// FPSCR, ISA PDF p. 146 and 147 (bits 32 to 63 of its numbering)
enum fpscr_bits : u64 { fpscr_vx = 0x20000000, fpscr_ox = 0x10000000, fpscr_zx = 0x04000000, fpscr_xx = 0x02000000 };

u64 rounding(u64 mxcsr) { return 0 - (mxcsr >> 13) & 3; }       // nearest, down, up, zero: 0 to 3 of x86, 0, 3, 2, 1 of FPSCR

u64 flags_of(u64 fpscr) {
    return (fpscr & fpscr_vx ? mxcsr_ie : 0) | (fpscr & fpscr_zx ? mxcsr_ze : 0) | (fpscr & fpscr_ox ? mxcsr_oe : 0) |
           (fpscr & fpscr_xx ? mxcsr_pe : 0);
}

template <class T> struct format;
template <> struct format<u32> {
    using lanes = __vector unsigned int;
    static constexpr u32 fraction = 23, count = 4, wide = 0;
};
template <> struct format<u64> {
    using lanes = xmm;
    static constexpr u32 fraction = 52, count = 2, wide = sse_double;
};

template <class T> struct number : format<T> {
    static constexpr u32 bits = sizeof(T) * 8, precision = format<T>::fraction + 1;
    static constexpr T one = 1, sign = one << (bits - 1), least_normal = one << format<T>::fraction,
                       infinity = T(sign - least_normal), quiet = least_normal >> 1, invalid = sign | infinity | quiet;

    static T size(T v) { return v & T(~sign); }
    static bool nan(T v) { return size(v) > infinity; }
    static bool signaling(T v) { return nan(v) && !(v & quiet); }
    static bool denormal(T v) { return size(v) && size(v) < least_normal; }
    static u32 exponent(T v) { return u32(size(v) >> format<T>::fraction); }
    static T significand(T v) { return exponent(v) ? (v & (least_normal - 1)) | least_normal : v & (least_normal - 1); }
    static bool less(T a, T b) {                         // of no NaN
        if (!size(a) && !size(b))
            return false;
        return (a ^ b) & sign ? (a & sign) != 0 : a & sign ? a > b : a < b;
    }
};

struct answer {
    u64 value;
    u64 before, after;                                   // the exceptions found before and after computing, p. 288
};

// One operation of POWER8 in all lanes of a register, with FPSCR's own state kept: gives its FPSCR.
template <class T> T compute(u64 operation, T a, T b, u64 round, u64 &fpscr) {
    typename format<T>::lanes x, y, r;
    for (u32 k = 0; k < format<T>::count; k++)
        x[k] = a, y[k] = b;
    double kept, now, start = __builtin_bit_cast(double, round);
#define P18_COMPUTE(text) \
    asm volatile("mffs %1\n\tmtfsf 255,%5\n\t" text "\n\tmffs %2\n\tmtfsf 255,%1" \
                 : "=&wa"(r), "=&d"(kept), "=&d"(now) : "wa"(x), "wa"(y), "d"(start))
    switch (operation | format<T>::wide) {
    case sse_add: P18_COMPUTE("xvaddsp %x0,%x3,%x4"); break;
    case sse_sub: P18_COMPUTE("xvsubsp %x0,%x3,%x4"); break;
    case sse_mul: P18_COMPUTE("xvmulsp %x0,%x3,%x4"); break;
    case sse_div: P18_COMPUTE("xvdivsp %x0,%x3,%x4"); break;
    case sse_sqrt: P18_COMPUTE("xvsqrtsp %x0,%x4"); break;
    case sse_add | sse_double: P18_COMPUTE("xvadddp %x0,%x3,%x4"); break;
    case sse_sub | sse_double: P18_COMPUTE("xvsubdp %x0,%x3,%x4"); break;
    case sse_mul | sse_double: P18_COMPUTE("xvmuldp %x0,%x3,%x4"); break;
    case sse_div | sse_double: P18_COMPUTE("xvdivdp %x0,%x3,%x4"); break;
    default: P18_COMPUTE("xvsqrtdp %x0,%x4");
    }
#undef P18_COMPUTE
    fpscr = __builtin_bit_cast(u64, now);
    return r[0];
}

// The result has no more digits than the format holds, whatever its exponent: what decides PE beside an unmasked OE or UE.
// Of finite numbers; no quotient by 0. Square roots neither overflow nor get tiny.
template <class T> bool exact(u64 operation, T a, T b) {
    using n = number<T>;
    unsigned __int128 x = n::significand(a), y = n::significand(b);
    if (!x || !y)
        return true;
    if (operation == sse_div) {                          // the divisor without its factors of 2 has to divide
        while (!(y & 1))
            y >>= 1;
        return u64(x) % u64(y) == 0;
    }
    if (operation == sse_mul) {
        x *= y;
    } else {
        s64 d = s64(n::exponent(a) ? n::exponent(a) : 1) - s64(n::exponent(b) ? n::exponent(b) : 1);
        if (d > s64(n::precision) + 1 || -d > s64(n::precision) + 1)       // neither is 0: the digits reach too far
            return false;
        (d > 0 ? x : y) <<= d > 0 ? d : -d;
        x = ((a ^ b) & n::sign ? 1 : 0) != (operation == sse_sub) ? (x > y ? x - y : y - x) : x + y;
        if (!x)
            return true;
    }
    while (!(x & 1))
        x >>= 1;
    return !(x >> n::precision);
}

// The result rounded with an exponent without bounds is below the least normal number, "non-zero and tiny", p. 113; asked
// where it was rounded to just that number. The smaller factor, or the dividend, is far below 1: made larger, it does not
// overflow.
template <class T> bool tiny(u64 operation, T a, T b, u64 round) {
    using n = number<T>;
    constexpr u32 by = n::bits == 32 ? 64 : 200;
    const T power = T(T((n::infinity >> n::fraction) / 2 + by) << n::fraction);
    T &small = operation == sse_div || n::size(a) < n::size(b) ? a : b;
    u64 fpscr;
    small = compute<T>(sse_mul, small, power, round, fpscr);
    return n::size(compute<T>(operation, a, b, round, fpscr)) < n::least_normal + (T(by) << n::fraction);
}

template <class T> answer arithmetic(u64 operation, T a, T b, u64 mxcsr) {
    using n = number<T>;
    if (operation == sse_sqrt)
        a = b;
    if (n::nan(a) || n::nan(b))                          // the first that is one, made quiet, p. 107
        return {T((n::nan(a) ? a : b) | n::quiet), n::signaling(a) || n::signaling(b) ? mxcsr_ie : 0, 0};
    u64 fpscr;
    T r = compute<T>(operation, a, b, rounding(mxcsr), fpscr);
    if (fpscr & fpscr_vx)
        return {n::invalid, mxcsr_ie, 0};
    if (fpscr & fpscr_zx)                                // before a denormal operand in the order of p. 114
        return {r, mxcsr_ze, 0};
    answer out{r, n::denormal(a) || n::denormal(b) ? mxcsr_de : 0, flags_of(fpscr) & (mxcsr_oe | mxcsr_pe)};
    if (out.after & mxcsr_oe && !(mxcsr & mxcsr_oe << 7) && exact(operation, a, b))
        out.after &= ~u64{mxcsr_pe};
    const bool inexact = fpscr & fpscr_xx;
    if (n::size(r) > n::least_normal || (!n::size(r) && !inexact) ||
        (n::size(r) == n::least_normal && !(inexact && tiny(operation, a, b, rounding(mxcsr)))))
        return out;
    if (!(mxcsr & mxcsr_ue << 7))                        // unmasked: exact or not, and FTZ has no effect, p. 259
        out.after = mxcsr_ue | (exact(operation, a, b) ? 0 : mxcsr_pe);
    else if (mxcsr & mxcsr_ftz)
        out = {T(r & n::sign), out.before, mxcsr_ue | mxcsr_pe};
    else if (inexact)
        out.after |= mxcsr_ue;
    return out;
}

// The predicates of cmpps, p. 880: equal, less, less or equal, unordered, and the four contraries. Those with an order
// report every NaN, the others a signaling one.
template <class T> answer compared(u64 predicate, T a, T b) {
    using n = number<T>;
    const bool contrary = predicate & 4;
    bool so;
    u64 found = 0;
    if (n::nan(a) || n::nan(b)) {
        so = (predicate & 3) == 3;
        if (((predicate & 3) - 1 & 3) < 2 || n::signaling(a) || n::signaling(b))
            found = mxcsr_ie;
    } else {
        const bool equal = a == b || (!n::size(a) && !n::size(b));
        so = (predicate & 3) == 0 ? equal : (predicate & 3) == 3 ? false : n::less(a, b) || ((predicate & 3) == 2 && equal);
        if (n::denormal(a) || n::denormal(b))
            found = mxcsr_de;
    }
    return {so != contrary ? T(~T(0)) : T(0), found, 0};
}

template <class T> answer chosen(bool greater, T a, T b) {     // the second for a NaN and for two zeros, p. 1308
    answer found = compared<T>(1, a, b);
    const bool nan = number<T>::nan(a) || number<T>::nan(b);
    return {!nan && (greater ? number<T>::less(b, a) : number<T>::less(a, b)) ? a : b, found.before, 0};
}

// 1/x and 1/sqrt(x) of any x; the inline code does those whose estimate is a normal number in every lane. No exceptions.
// "A denormal source value is treated as a 0.0 (of the same sign)", p. 1827, 1883
u32 estimate(bool root, u32 x) {
    using n = number<u32>;
    if (n::nan(x))
        return x | n::quiet;
    if (n::exponent(x) == 0)
        return (x & n::sign) | n::infinity;
    if (root && x & n::sign)
        return n::invalid;
    if (n::size(x) == n::infinity)
        return x & n::sign;
    // "Input values in between this range may or may not produce tiny results": from 2^126 on they do, as the processors have it
    if (!root && n::size(x) >= 0x7E800000)
        return x & n::sign;
    u32 lowered = 0;
    if (!root && n::exponent(x) > 200)                   // 1/x of x / 2^64, and the result as much smaller
        lowered = 64u << n::fraction;
    __vector float v = (__vector float)(__vector unsigned int){x - lowered, x - lowered, x - lowered, x - lowered};
    u32 r = ((__vector unsigned int)(root ? __builtin_altivec_vrsqrtefp(v) : __builtin_altivec_vrefp(v)))[0];
    return n::size(r) < lowered + n::least_normal ? r & n::sign : r - lowered;       // "Tiny results are always flushed"
}

template <class T> T without_denormal(T v) { return number<T>::denormal(v) ? T(v & number<T>::sign) : v; }

// The flags go up in state::mxcsr; the second look only if the first ends nothing, p. 290.
void report(state *s, u64 before, u64 after) {
    const u64 unmasked = ~(s->mxcsr >> 7) & mxcsr_flags, found = before & unmasked ? before : before | after;
    s->mxcsr |= found | (found & unmasked ? mxcsr_raise : 0);
}

template <class T> xmm each(state *s, u64 what, xmm first, xmm second) {
    using lanes = typename format<T>::lanes;
    const u64 operation = what & 31, mxcsr = s->mxcsr;
    lanes a = (lanes)first, b = (lanes)second, r;
    u64 before = 0, after = 0;
    for (u32 k = 0; k < format<T>::count; k++) {
        T x = a[k], y = b[k];
        if (operation == sse_rcp || operation == sse_rsqrt) {
            if constexpr (sizeof(T) == 4)
                r[k] = estimate(operation == sse_rsqrt, y);
        } else {
            if (mxcsr & mxcsr_daz)
                x = without_denormal(x), y = without_denormal(y);
            answer one = operation >= sse_compare ? compared<T>(operation & 7, x, y) :
                         operation == sse_min || operation == sse_max ? chosen<T>(operation == sse_max, x, y) :
                         arithmetic<T>(operation, x, y, mxcsr);
            r[k] = T(one.value);
            before |= one.before;
            after |= one.after;
        }
        if (what & sse_scalar) {
            for (u32 j = 1; j < format<T>::count; j++)
                r[j] = r[0];
            break;
        }
    }
    report(s, before, after);
    return (xmm)r;
}

template <class T> u64 ordered(state *s, u64 what, xmm first, xmm second) {
    T a = ((typename format<T>::lanes)first)[0], b = ((typename format<T>::lanes)second)[0];
    if (s->mxcsr & mxcsr_daz)
        a = without_denormal(a), b = without_denormal(b);
    report(s, compared<T>(what & 7, a, b).before, 0);
    if (number<T>::nan(a) || number<T>::nan(b))
        return 1 << at_cf | 1 << at_pf | 1 << at_zf;
    return number<T>::less(a, b) ? 1 << at_cf : number<T>::less(b, a) ? 0 : 1 << at_zf;
}

}  // namespace

extern "C" {

// Of an x86 MXCSR and the FPSCR the guest's code had.
u64 p18_mxcsr_of(u64 mxcsr, u64 fpscr) { return mxcsr | flags_of(fpscr); }

// Before guest code runs, and after ldmxcsr: FPSCR without flags, with MXCSR's rounding, no exception enabled.
[[gnu::noinline]] void p18_mxcsr_enter(const state *s) {
    asm volatile("mtfsf 255,%0" : : "d"(__builtin_bit_cast(double, rounding(s->mxcsr))));
}

// After guest code, and for stmxcsr: the whole MXCSR. FPSCR keeps what it has.
[[gnu::noinline]] u64 p18_mxcsr_leave(const state *s) {
    double fpscr;
    asm volatile("mffs %0" : "=d"(fpscr));
    return p18_mxcsr_of(s->mxcsr, __builtin_bit_cast(u64, fpscr));
}

// An operation on XMM registers; `what`: sse_operation. The flags go to state::mxcsr, with mxcsr_raise when #XM is due.
xmm p18_sse_exact(state *s, u64 what, xmm a, xmm b) {
    return what & sse_double ? each<u64>(s, what, a, b) : each<u32>(s, what, a, b);
}

// comis (sse_compare + 1) and ucomis (sse_compare), first lanes: CF, PF and ZF at their places, p. 905.
u64 p18_sse_ordered(state *s, u64 what, xmm a, xmm b) {
    return what & sse_double ? ordered<u64>(s, what, a, b) : ordered<u32>(s, what, a, b);
}

}  // extern "C"

}  // namespace p18
