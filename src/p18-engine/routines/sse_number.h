// The numbers of SSE for the routines that go by x86's rules lane by lane (routines/sse_fp.cpp, routines/sse_cvt.cpp).
// Page numbers are those of the PDF of Intel's combined manual, 325462.
#pragma once
#include "routine.h"
#include "sse_fp.h"

namespace p18 {
namespace {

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

template <class T> T without_denormal(T v) { return number<T>::denormal(v) ? T(v & number<T>::sign) : v; }

// The flags go up in state::mxcsr; the second look only if the first ends nothing, p. 290.
void report(state *s, u64 before, u64 after) {
    const u64 unmasked = ~(s->mxcsr >> 7) & mxcsr_flags, found = before & unmasked ? before : before | after;
    s->mxcsr |= found | (found & unmasked ? mxcsr_raise : 0);
}

}  // namespace
}  // namespace p18
