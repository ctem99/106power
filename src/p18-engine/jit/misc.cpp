// The rest: instructions that a routine does whole (whole.h), those that end in an exception, and the small ones of the family.
#include "maker.h"
#include "whole.h"

namespace p18 {

// The words of the instruction are among the literals.
u64 maker::whole_words_of_it() {
    if (words_at)
        return words_at;
    u64 words[whole_words(4)] = {};
    static_assert(sizeof words >= sizeof(whole_instruction));
    whole_instruction w{pc, next, 0, *i};
    u32 available = 0;
    const u8 *b = j.guest(j.guest_context, pc, &available);
    for (u32 k = 0; b && i->family != family_mmx && k + 1 < i->length && k + 1 < available; k++)
        if (b[k] >> 3 == 0xD8 >> 3) {                    // the lower 3 bits of the first byte after the prefixes, and the second
            w.x87_opcode = u64(b[k] & 7) << 8 | b[k + 1];
            break;
        }
    __builtin_memcpy(words, &w, sizeof w);
    return words_at = literal(c, words, whole_words(i->count));
}

bool maker::by_routine() {
    const u64 words = whole_words_of_it();
    spill();
    constant(c, 4, words);
    bl(c, j.at.instruction);
    forget();
    return true;
}

stub &maker::seldom(enum stub::kind what, u32 bit, bool when) { return otherwise(what, bit, when, whole_words_of_it()); }

// An exception that comes whenever the instruction runs. A trap (`after`) finds the address of the next one.
void maker::raise(u32 vector, u32 error, bool after) {
    spill();
    set_rip(after ? next : pc);
    li(c, 4, s64(vector));
    li(c, 5, s64(error));
    bl(c, j.at.trap);
    b(c, j.at.leave);
    ended = true;
}

// After these the region is at its end.
bool ends_region(u32 op) {
    switch (op) {
    case op_syscall: case op_int: case op_int1: case op_int3: case op_ud2: case op_rdpmc:
    case op_hlt: case op_cli: case op_sti: case op_in: case op_out:
        return true;
    }
    return false;
}

bool maker::misc() {
    enum : u32 { debug_exception = 1, breakpoint = 3, overflow = 4, undefined_opcode = 6, protection = 13 };
    const operand &to = i->operands[0], &from = i->operands[1];
    switch (i->op) {
    case op_nop:                                         // the address of the long forms is not used
    case op_endbr32:
    case op_endbr64:
        return true;
    case op_pause:                                       // "yield": the core's other threads get more of it: Power ISA 2.07B
        or_(c, 27, 27, 27);
        return true;
    case op_prefetchnta: case op_prefetcht0: case op_prefetcht1: case op_prefetcht2:
        dcbt(c, 0, 0, single(address_of(to)));
        return true;
    case op_prefetchw:
        dcbtst(c, 0, 0, single(address_of(to)));
        return true;
    case op_clflush: {                                   // faults as a load does, on both, p. 848
        const u32 at = single(address_of(to));
        fault();
        dcbf(c, 0, 0, at);
        return true;
    }
    case op_xlatb: {                                     // AL := [RBX + AL], p. 2871
        const u32 at = temporary();
        rldicl(c, at, host_of(0), 0, 56);
        add(c, at, at, host_of(3));
        if (i->address_size < 64)
            rldicl(c, at, at, 0, 64 - i->address_size);
        if (i->segment == seg_fs || i->segment == seg_gs) {
            operand o{};
            o.segment = i->segment;
            ld(c, 0, base_of(o), state_register);
            add(c, at, at, 0);
        }
        guest_load(8, at, at_register(at, 0));
        write_guest(0, 8, at, true);
        return true;
    }
    case op_rdtsc: {                                     // the time base into EDX:EAX, p. 1850
        const u32 now = temporary();
        mftb(c, now);
        writing(host_of(0));
        writing(host_of(2));
        rldicl(c, host_of(0), now, 0, 32);
        rldicl(c, host_of(2), now, 32, 32);
        used_as(32, host_of(0));
        used_as(32, host_of(2));
        return true;
    }
    case op_mov:
        if (from.kind == segment_register) {             // into a register of more than 16 bits with zeros above it, p. 1317
            const u32 t = temporary();
            li(c, t, __builtin_offsetof(state, selector) + 2 * from.reg);
            lhzx(c, t, state_register, t);
            write(to, t, true);
            return true;
        }
        return by_routine();
    case op_syscall: {                                   // the routine gives the address to go on at
        const u64 words = whole_words_of_it();
        spill();
        set_rip(pc);
        constant(c, 4, words);
        bl(c, j.at.whole);
        b(c, j.at.leave);
        ended = true;
        return true;
    }
    case op_int: {
        const u32 vector = u32(to.value) & 0xFF;         // the gates of 3 and 4 alone are a program's
        if (vector == breakpoint || vector == overflow)
            raise(vector, 0, true);
        else
            raise(protection, vector * 8 + 2);
        return true;
    }
    case op_int3: raise(breakpoint, 0, true); return true;
    case op_int1: raise(debug_exception, 0, true); return true;
    case op_ud2: raise(undefined_opcode); return true;
    case op_rdpmc:                                       // no counter is presented, so every number is a wrong one, p. 1840
    case op_hlt:                                         // at privilege 0 only
    case op_cli: case op_sti: case op_in: case op_out:   // IOPL is 0
        raise(protection);
        return true;
    default:                                             // cpuid, rdtscp, fxsave, fxrstor
        return by_routine();
    }
}

}  // namespace p18
