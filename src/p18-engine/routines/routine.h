// Routines: what is too long or too rare to be written as IR. Each file of this directory is built for both host byte
// orders into bitcode, which the translator links into what it makes, so that a short routine can be inlined.
//   - extern "C", its name beginning with p18_; numbers are passed and returned as u64, XMM registers as xmm.
//   - no library, no exceptions, no static constructors.
//   - called by frame::call: a function of its arguments. By frame::call_with_state: the state block comes first and holds
//     the whole state, rip being the instruction.
//   - guest memory only through load<T>, store<T> and assembly with P18_MAPPED, so that a fault there finds the state.
#pragma once
#include "state.h"

namespace p18 {

using xmm = __vector unsigned long long;

constexpr bool little_host = __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__;

// The fault map's entry for the instruction at a label: every guest value is in the state block (lift/memory.cpp).
#define P18_MAPPED(label) \
    "\n\t.pushsection p18map,\"a\",@progbits\n\t.balign 8\n\t.8byte " label "\n\t.8byte 0\n\t.byte 0\n\t.popsection\n"

template <class T> inline T turned(T v) {         // between a number and how it lies in guest memory
    if constexpr (little_host || sizeof(T) == 1)
        return v;
    else if constexpr (sizeof(T) == 2)
        return T(__builtin_bswap16(v));
    else if constexpr (sizeof(T) == 4)
        return T(__builtin_bswap32(v));
    else
        return T(__builtin_bswap64(v));
}

template <class T> inline T load(u64 at) {
    u64 v;
    if constexpr (sizeof(T) == 1)
        asm volatile("1:\tlbzx %0,0,%1" P18_MAPPED("1b") : "=r"(v) : "r"(at) : "memory");
    else if constexpr (sizeof(T) == 2)
        asm volatile("1:\tlhzx %0,0,%1" P18_MAPPED("1b") : "=r"(v) : "r"(at) : "memory");
    else if constexpr (sizeof(T) == 4)
        asm volatile("1:\tlwzx %0,0,%1" P18_MAPPED("1b") : "=r"(v) : "r"(at) : "memory");
    else
        asm volatile("1:\tldx %0,0,%1" P18_MAPPED("1b") : "=r"(v) : "r"(at) : "memory");
    return turned(T(v));
}

template <class T> inline void store(u64 at, T value) {
    u64 v = turned(value);
    if constexpr (sizeof(T) == 1)
        asm volatile("1:\tstbx %0,0,%1" P18_MAPPED("1b") : : "r"(v), "r"(at) : "memory");
    else if constexpr (sizeof(T) == 2)
        asm volatile("1:\tsthx %0,0,%1" P18_MAPPED("1b") : : "r"(v), "r"(at) : "memory");
    else if constexpr (sizeof(T) == 4)
        asm volatile("1:\tstwx %0,0,%1" P18_MAPPED("1b") : : "r"(v), "r"(at) : "memory");
    else
        asm volatile("1:\tstdx %0,0,%1" P18_MAPPED("1b") : : "r"(v), "r"(at) : "memory");
}

}  // namespace p18
