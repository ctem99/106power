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
    if (kind == flags_floats) {
        const u64 infinite = size == 64 ? 0x7FF0000000000000 : 0x7F800000, a = result & (top - 1), b = operand & (top - 1);
        if (a > infinite || b > infinite)
            return u64{1} << at_c | u64{1} << at_v;
        if (result == operand || !(a | b))
            return u64{1} << at_z | u64{1} << at_c;
        const bool less = result & top ? !(operand & top) || a > b : !(operand & top) && a < b;
        return less ? u64{1} << at_n : u64{1} << at_c;
    }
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

// A system register that a program may read and the state block has not: op0:op1:CRn:CRm:op2 of its name. The description is that of
// the presented processor as arm64 Linux gives it to a program, read there; the counter goes at 24 MHz, as its frequency says, and is made of POWER8's time base of 512 MHz (POWER8 user manual, "Time base").
extern "C" u64 p18_arm64_read_system(state *s, u64 reg) {
    switch (reg) {
    case 0xD801: return 0x9444C004;                      // CTR_EL0: lines of 64 bytes
    case 0xD807: return 4;                               // DCZID_EL0: dc zva clears 64 bytes
    case 0xDF00: return 24000000;                        // CNTFRQ_EL0
    case 0xDF02:                                         // CNTVCT_EL0, CNTVCTSS_EL0
    case 0xDF06: return __builtin_ppc_get_timebase() * 3 / 64;
    case 0xC000: return 0x610F0000;                      // MIDR_EL1
    case 0xC005: return 0x80000000;                      // MPIDR_EL1
    case 0xC006: return 0;                               // REVIDR_EL1
    case 0xC020: return 0x0001000000110011;              // ID_AA64PFR0_EL1
    case 0xC028: return 6;                               // ID_AA64DFR0_EL1
    case 0xC030: return 0x0021100110212120;              // ID_AA64ISAR0_EL1
    case 0xC031: return 0x0001100211002;                 // ID_AA64ISAR1_EL1
    case 0xC038: return 0x111FF000000;                   // ID_AA64MMFR0_EL1
    case 0xC03A: return 0x100000000;                     // ID_AA64MMFR2_EL1
    default:
        if ((reg & ~0x7Full) == 0xC000)                  // the others of the description read as 0
            return 0;
        p18_drop_stack(reinterpret_cast<p18::state *>(s), p18_arm64_trap(s, u64(trap::undefined), 0));
    }
}

}  // namespace p18::arm64
