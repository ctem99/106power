// The routines of arm64 code (../routines/routine.h): functions of their arguments.
#include "../routines/routine.h"
#include "state.h"

namespace p18::arm64 {

extern "C" u64 p18_arm64_flags(u64 kind, u64 result, u64 operand, u64 bits) {
    const u32 size = u32(kind >> 8);
    kind &= 0xFF;
    if (kind == flags_plain)
        return bits & 15ull << at_v;
    const u64 mask = size == 64 ? ~u64{0} : (u64{1} << size) - 1, top = u64{1} << (size - 1);
    result &= mask, operand &= mask;
    u64 flags = (result & top ? u64{1} << at_n : 0) | (result ? 0 : u64{1} << at_z);
    if (kind == flags_result)
        return flags;
    const u64 in = bits & 1;
    if (kind == flags_add) {
        const u64 a = result - operand - in;
        return flags | (result < operand || (in && result == operand) ? u64{1} << at_c : 0) | ((a ^ result) & (operand ^ result) & top ? u64{1} << at_v : 0);
    }
    const u64 a = (result + operand + in) & mask;
    return flags | (a < operand || (in && a == operand) ? 0 : u64{1} << at_c) | ((a ^ operand) & (a ^ result) & top ? u64{1} << at_v : 0);
}

// CRC-32 of the number's bytes, the lowest first: the polynomial with its bits in the other order (ARM C6.2, CRC32B and CRC32CB).
static u64 checksum(u64 sum, u64 number, u64 bytes, u32 polynomial) {
    u32 v = u32(sum);
    for (u64 k = 0; k < bytes; k++) {
        v ^= u32(number >> 8 * k) & 0xFF;
        for (u32 bit = 0; bit < 8; bit++)
            v = v >> 1 ^ (v & 1 ? polynomial : 0);
    }
    return v;
}

extern "C" u64 p18_arm64_crc32(u64 sum, u64 number, u64 bytes) { return checksum(sum, number, bytes, 0xEDB88320); }
extern "C" u64 p18_arm64_crc32c(u64 sum, u64 number, u64 bytes) { return checksum(sum, number, bytes, 0x82F63B78); }

}  // namespace p18::arm64
