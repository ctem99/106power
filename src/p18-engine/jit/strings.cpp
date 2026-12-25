// The JIT's family `strings`. A repeated instruction goes to the routine p18_jit_string (rep.cpp); a single one is a few
// instructions here.
#include "maker.h"

namespace p18 {

bool maker::strings() {
    constexpr s64 at_other = __builtin_offsetof(state, other_flags);
    if (i->op == op_cld || i->op == op_std) {
        const u32 t = temporary();
        ld(c, t, at_other, state_register);
        if (i->op == op_cld)
            rlwinm(c, t, t, 0, 22, 20);                  // DF, bit 10
        else
            ori(c, t, t, 1u << 10);
        if (i->op == op_cld)
            clear_above(c, t, t, 32);                    // a mask that goes round takes the upper half too
        std(c, t, at_other, state_register);
        return true;
    }
    const string_kind what = string_kind_of(i->op);
    if (what == string_kind::none)
        return false;
    const u32 size = i->size, wide = i->address_size;
    if (i->prefixes & (prefix_rep | prefix_repne)) {
        u32 segment = no_segment;
        for (u32 k = 0; k < i->count; k++)
            if (i->operands[k].kind == memory && based(i->operands[k]))
                segment = i->operands[k].segment;
        spill();
        set_rip(pc);
        constant(c, 4, string_word(*i, segment));
        bl(c, j.at.string);
        short_registers = zero_registers = extended = 0;
        open = open_all;
        return true;
    }
    // the operands: which is where RSI points, and which where RDI does
    const operand *by_si = nullptr, *by_di = nullptr;
    for (u32 k = 0; k < i->count; k++)
        if (i->operands[k].kind == memory)
            (i->operands[k].reg == 6 ? by_si : by_di) = &i->operands[k];
    const u32 step = temporary();
    if (what == string_kind::movs || what == string_kind::lods) {
        const u32 v = temporary();
        guest_load(size, v, address_of(*by_si));
        if (what == string_kind::movs) {
            guest_store(size, v, address_of(*by_di));
        } else if (size == 64 || size == 32) {
            write_guest(0, size, v, true);
        } else {
            write_guest(0, size, v);
        }
    } else if (what == string_kind::stos) {
        guest_store(size, rax, address_of(*by_di));
    } else {
        const u32 a = what == string_kind::cmps ? (live_after ? slot() : temporary()) : u32{rax}, b_ = live_after ? slot() : temporary();
        if (what == string_kind::cmps)
            guest_load(size, a, address_of(*by_si));
        guest_load(size, b_, address_of(*by_di));
        replace();
        if (live_after)
            flags = {made::sub, u8(size), false, true, false, source::of_number(0), source::of(b_, true), source::of_number(0),
                     source::of(a, what == string_kind::cmps)};
    }
    ld(c, step, at_other, state_register);
    move_bit(step, step, 10, u32(__builtin_ctz(size / 4)));     // twice the size when DF is set
    subfic(c, step, step, size / 8);
    const operand *const both[] = {by_si, by_di};
    for (const operand *o : both)
        if (o) {
            const u32 r = host_of(o->reg);
            writing(r);
            add(c, r, r, step);
            if (wide == 32) {
                clear_above(c, r, r, 32);
                used_as(32, r);
            }
        }
    return true;
}

}  // namespace p18
