// The engine's state block: one for each guest thread, used by the translator (for the offsets), the routines and the
// runtime. At every region boundary the whole guest state is in it; inside a region it is what the fault map says.
// Numbers are in the host's byte order, and the layout is the same whatever that order is.
#pragma once
#include "insn.h"

namespace p18 {

// Whose flags `flag_bits`, `flag_result` and `flag_operand` hold: flag_kind = kind | size in bits << 8. The two numbers
// may hold anything above their size.
enum flag_kind : u64 {
    flags_plain,          // flag_bits has all six, at their places in EFLAGS
    flags_add,            // result = a + operand + carry; the carry that went in is bit 0 of flag_bits
    flags_sub,            // result = a - operand - borrow; the borrow that went in is bit 0 of flag_bits
    flags_result,         // ZF, SF and PF by the result; CF, AF and OF in flag_bits, at their places
};

enum flag_place : u64 { at_cf = 0, at_pf = 2, at_af = 4, at_zf = 6, at_sf = 7, at_of = 11 };
constexpr u64 six_flags = 1u << at_cf | 1u << at_pf | 1u << at_af | 1u << at_zf | 1u << at_sf | 1u << at_of;

struct x87_value {
    u64 significand;
    u64 sign_exponent;    // 16 bits
};

struct state {
    // the engine's own
    u64 lookup;           // the thread's table of regions: lookup_entry[lookup_entries]
    u64 poll_page;        // read before each jump that may close a loop; a fault there is the runtime's, to stop the thread
    u64 host_stack_limit;
    u64 scratch[4];       // the runtime's; no region touches them. [2], [3]: of p18_update (routines/locked.cpp)
    u64 alone;            // not 0: nobody but this thread can write its memory, so nobody sees in which order it reads
    // the guest's
    u64 gpr[16];          // in the order of the encodings
    u64 rip;              // set before a trap or a call of a routine: the instruction. A region returns where to go on
    u64 flag_kind, flag_result, flag_operand, flag_bits;
    u64 other_flags;      // EFLAGS without the six: bit 1, TF, IF, DF, NT, AC, ID
    u64 fs_base, gs_base;
    u64 mxcsr;
    u64 x87_control, x87_status, x87_tag;     // the tag as fxsave has it: bit n set, register n is not empty
    // the last x87 instruction that was not a control instruction, the last operand in memory of one, and the 11 bits of
    // the last that met an exception that was not masked: for fnstenv, fnsave and fxsave
    u64 x87_ip, x87_dp, x87_opcode;
    x87_value x87[8];     // by register, not from the top
    alignas(16) u64 xmm[16][2];               // the low half first
    alignas(16) u16 selector[6];              // ES, CS, SS, DS, FS, GS; the bases are fs_base and gs_base
};
static_assert(sizeof(state) == 0x40 + 32 * 8 + 128 + 256 + 16 && __builtin_offsetof(state, xmm) % 16 == 0);

// A region: runs from its entry until control leaves it, and returns the guest address to go on at.
using region = u64 (*)(state *);

// The table of regions, by the low 16 bits of the guest address. An empty entry has an address of another place.
struct lookup_entry {
    u64 address;
    region code;
};
constexpr u64 lookup_entries = 65536;

// What regions ask of the runtime about calls; the whole guest state is in the block.
extern "C" {
region p18_find(state *, u64 address);                    // the region there, of which the table has none; enters it
[[noreturn]] void p18_drop_stack(state *, u64 address);   // starts the host's stack again and goes on at the address

// What the system that runs the guest does. p18_syscall: the instruction's own part is done, RCX being the address after it
// and R11 the flags, and state::rip is the instruction; gives the address to go on at. p18_load_segment: a
// selector into a segment register, FS and GS (4, 5) with the base, or the exception that this raises.
u64 p18_syscall(state *);
void p18_load_segment(state *, u64 which, u64 selector);

// The host as the guest sees it: which of its threads runs this, how many it has, and how many a core has (a power of 2).
struct host_threads {
    u64 number, all, per_core;
};
void p18_host_threads(host_threads *);
}

}  // namespace p18
