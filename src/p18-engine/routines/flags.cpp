// The six flags out of the lazy record of the state block.
#include "routine.h"

namespace p18 {

extern "C" [[gnu::const]] u64 p18_flags(u64 kind, u64 result, u64 operand, u64 bits) {
    if (u8(kind) == flags_plain)
        return bits & six_flags;
    u32 empty = 64 - u32(kind >> 8 & 0xFF);          // the operands at the left end of 64 bits, where compares fit any size
    u64 r = result << empty, b = operand << empty, sign = u64{1} << 63;
    u64 flags = u64{r == 0} << at_zf | r >> 63 << at_sf | u64(~__builtin_popcountll(result & 0xFF) & 1) << at_pf;
    if (u8(kind) == flags_result)
        return flags | (bits & (1u << at_cf | 1u << at_af | 1u << at_of));
    u64 a, in = (bits & 1) << empty, cf, of;
    if (u8(kind) == flags_add) {
        a = r - b - in;
        cf = r < b || (in && r == b);
        of = (a ^ r) & (b ^ r) & sign;
    } else {
        a = r + b + in;
        cf = a < b || (in && a == b);
        of = (a ^ b) & (a ^ r) & sign;
    }
    return flags | cf << at_cf | u64{of != 0} << at_of | ((a ^ b ^ r) >> empty >> 4 & 1) << at_af;
}

}  // namespace p18
