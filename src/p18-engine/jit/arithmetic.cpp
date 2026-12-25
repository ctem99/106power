// The JIT's family `arithmetic`: the results, and of what the flags are made. x86's flags of a sum do not tell which of the
// two numbers was which, so that the record of flags.cpp takes the one that is still there.
#include "maker.h"

namespace p18 {

// and, or, xor. True when nothing is above 32 bits.
static bool logic(maker &m, u32 op, u32 to, source a, source by) {
    code &c = m.c;
    if (!by.reg) {
        const u32 low = u32(by.number) & 0xFFFF, high = u32(by.number) >> 16;
        if (op == op_and) {
            if (by.number >= 0 && !high) {
                m.condition_held ? void(m.wrong = true) : andi_(c, to, a.reg, low);
                return true;
            }
            const u32 zeros_below = u32(__builtin_ctz(u32(by.number)));
            if (by.number < 0 && u32(by.number) == ~0u << zeros_below) {
                rldicr(c, to, a.reg, 0, 63 - zeros_below);
                return a.clean;
            }
            constant(c, 0, u64(s64{by.number}));
            and_(c, to, a.reg, 0);
            return a.clean || by.number >= 0;
        }
        if (by.number < 0) {
            constant(c, 0, u64(s64{by.number}));
            op == op_or ? or_(c, to, a.reg, 0) : xor_(c, to, a.reg, 0);
            return false;
        }
        u32 at = a.reg;
        if (low || !high) {
            op == op_or ? ori(c, to, at, low) : xori(c, to, at, low);
            at = to;
        }
        if (high)
            op == op_or ? oris(c, to, at, high) : xoris(c, to, at, high);
        return a.clean;
    }
    if (op == op_and) {
        and_(c, to, a.reg, by.reg);
        return a.clean || by.clean;
    }
    op == op_or ? or_(c, to, a.reg, by.reg) : xor_(c, to, a.reg, by.reg);
    return a.clean && by.clean;
}

bool maker::arithmetic() {
    const operand &to = i->operands[0], &from = i->operands[1];
    const u32 size = i->size, target = i->count ? whole_target(to) : 0;
    const source none_ = source::of_number(0);
    const bool same = i->count == 2 && to.kind == gpr && from.kind == gpr && to.reg == from.reg && to.high == from.high;
    // where a number goes that the flags will need and that is in no register of its own
    auto place_for = [&](const operand &o) { return live_after && (o.kind == memory || o.high) ? slot() : 0; };
    auto kept = [&](source s) {                          // the same number when the target is written
        if (!live_after || !s.reg || to.kind != gpr || s.reg != host_of(to.reg))
            return s;
        const u32 r = slot();
        mr(c, r, s.reg);
        return source::of(r, s.clean);
    };
    switch (i->op) {
    case op_add:
    case op_adc:
    case op_sub:
    case op_sbb:
    case op_and:
    case op_or:
    case op_xor: {
        const bool adds = i->op == op_add || i->op == op_adc, subtracts = i->op == op_sub || i->op == op_sbb;
        const source in = i->op == op_adc || i->op == op_sbb ? carry() : none_;
        if (same && target && (i->op == op_xor || subtracts)) {
            replace();
            writing(target);
            if (in.reg) {                                // all bits the borrow
                neg(c, target, in.reg);
                if (size == 32)
                    clear_above(c, target, target, 32);
            } else {
                constant(c, target, in.number ? size == 32 ? u64{0xFFFFFFFF} : ~u64{0} : 0);
                zero_registers |= in.number ? 0 : 1u << target;
            }
            used_as(size == 32 || (!in.reg && !in.number) ? 32 : 64, target);
            if (live_after) {
                if (subtracts)
                    flags = {made::sub, u8(size), true, false, false, source::of(target, true), none_, in, none_};
                else
                    set_result(size, source::of(target, true), none_);
            }
            return true;
        }
        place p{};
        source a;
        if (to.kind == memory) {
            p = update_at(to);
            a = source::of(temporary(), true);
            update_load(to.size, a.reg, p);
        } else {
            a = read(to);
        }
        source b_ = read(from, place_for(from));
        if (adds || subtracts)
            b_ = kept(b_);
        if (target) {
            replace();
            writing(target);
        }
        const u32 r = target ? target : slot_or_temporary();
        bool is_clean = false;
        if (adds) {
            b_.reg ? add(c, r, a.reg, b_.reg) : add_constant(r, a.reg, s64{b_.number} + (in.reg ? 0 : in.number));
            if (in.reg)
                add(c, r, r, in.reg);
            else if (in.number && b_.reg)
                addi(c, r, r, 1);
        } else if (subtracts) {
            b_.reg ? subf(c, r, b_.reg, a.reg) : add_constant(r, a.reg, -s64{b_.number} - (in.reg ? 0 : in.number));
            if (in.reg)
                subf(c, r, in.reg, r);
            else if (in.number && b_.reg)
                addi(c, r, r, -1);
        } else {
            is_clean = logic(*this, i->op, r, a, b_);
        }
        if (target) {
            if (size == 32 && !is_clean)
                clear_above(c, target, target, 32);
            used_as(size, target);
        } else if (to.kind == memory) {
            update_store(size, r, p);
            replace();
        } else {
            replace();
            write(to, r);
        }
        if (!live_after)
            return true;
        const source whole = source::of(r, target ? size == 32 : is_clean && size == 32);
        if (adds || subtracts)
            flags = {adds ? made::add : made::sub, u8(size), true, false, false, whole, b_, in, none_};
        else
            set_result(size, whole, none_);
        return true;
    }
    case op_cmp:
    case op_test: {
        const source a = read(to, place_for(to)), b_ = same && i->op == op_test ? a : read(from, place_for(from));
        if (!live_after)
            return true;
        replace();
        if (i->op == op_cmp) {
            flags = {made::sub, u8(size), false, true, false, none_, b_, none_, a};
        } else if (same) {
            set_result(size, a, none_);
        } else {
            const u32 r = slot();
            const bool is_clean = logic(*this, op_and, r, a, b_);
            set_result(size, source::of(r, is_clean && size == 32), none_);
        }
        return true;
    }
    case op_neg:
    case op_not:
    case op_inc:
    case op_dec: {
        const bool step = i->op == op_inc || i->op == op_dec;
        const source in = step && (live_flags & cf) ? carry() : none_;
        place p{};
        source a;
        if (to.kind == memory) {
            p = update_at(to);
            a = source::of(i->op == op_neg ? slot_or_temporary() : temporary(), true);
            update_load(to.size, a.reg, p);
        } else {
            a = read(to, i->op == op_neg ? place_for(to) : 0);
        }
        if (i->op == op_neg)
            a = kept(a);
        if (target) {
            if (i->op != op_not)
                replace();
            writing(target);
        }
        const u32 r = target ? target : i->op == op_not ? temporary() : slot_or_temporary();
        if (i->op == op_not)
            nor(c, r, a.reg, a.reg);
        else if (i->op == op_neg)
            neg(c, r, a.reg);
        else
            addi(c, r, a.reg, i->op == op_inc ? 1 : -1);
        if (target) {
            if (size == 32)
                clear_above(c, target, target, 32);
            used_as(size, target);
        } else {
            if (to.kind == memory)
                update_store(size, r, p);
            if (i->op != op_not)
                replace();
            if (to.kind != memory)
                write(to, r);
        }
        if (!live_after || i->op == op_not)
            return true;
        const source whole = source::of(r, target && size == 32);
        if (step)
            flags = {i->op == op_inc ? made::inc : made::dec, u8(size), true, false, false, whole, none_, in, none_};
        else
            flags = {made::sub, u8(size), true, true, false, whole, a, none_, none_};
        return true;
    }
    case op_lahf: {
        const u32 w = word(), t = temporary();
        andi_(c, t, w, u32(six_flags) & 0xFF);
        ori(c, t, t, 2);
        writing(rax);
        rldimi(c, rax, t, 8, 48);
        return true;
    }
    case op_sahf: {
        if (!live_after)
            return true;
        const u32 w = live_flags & of ? word() : 0, r = slot();
        rldicl(c, r, rax, 56, 56);
        andi_(c, r, r, u32(six_flags) & 0xFF);
        if (w)
            insert_bit(r, w, at_of, at_of);
        set_word(r);
        return true;
    }
    case op_clc:
    case op_stc:
        if (!live_after)
            return true;
        if (others_live())
            spill();
        set_carry(source::of_number(i->op == op_stc));
        return true;
    case op_cmc: {
        if (others_live())
            spill();
        const source in = carry();
        if (!in.reg) {
            set_carry(source::of_number(!in.number));
        } else {
            const u32 r = slot();
            xori(c, r, in.reg, 1);
            set_carry(source::of(r, true));
        }
        return true;
    }
    case op_pushfw:
    case op_pushfq: {
        const u32 w = word(), t = temporary();
        ld(c, t, __builtin_offsetof(state, other_flags), state_register);
        or_(c, t, t, w);
        rlwinm(c, t, t, 0, 16, 13);                      // without RF and VM; the mask goes round, over the upper half too
        clear_above(c, t, t, 32);
        push(size, t);
        return true;
    }
    case op_popfw:
    case op_popfq: {
        constexpr u32 for_16 = 1u << 8 | 1u << 10 | 1u << 14, for_64 = for_16 | 1u << 18 | 1u << 21;
        const u32 t = temporary(), other = temporary(), mask = temporary();
        guest_load(size, t, at_register(rsp, 0));
        replace();
        writing(rsp);
        addi(c, rsp, rsp, size / 8);
        ld(c, other, __builtin_offsetof(state, other_flags), state_register);
        constant(c, mask, size == 16 ? for_16 : for_64);
        andc(c, other, other, mask);
        and_(c, mask, mask, t);
        or_(c, other, other, mask);
        std(c, other, __builtin_offsetof(state, other_flags), state_register);
        const u32 r = slot();
        andi_(c, r, t, u32(six_flags));
        set_word(r);
        return true;
    }
    }
    return false;
}

}  // namespace p18
