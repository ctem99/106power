// The six flags in the JIT. An instruction that sets them leaves a record of what they are made of (maker.h `record`), in the
// registers that have the numbers anyway; code is written when an instruction asks for a flag or the region is left.
#include "maker.h"

namespace p18 {

constexpr s64 at_kind = __builtin_offsetof(state, flag_kind), at_result = __builtin_offsetof(state, flag_result),
              at_operand = __builtin_offsetof(state, flag_operand), at_bits = __builtin_offsetof(state, flag_bits);

u32 read_by_condition(u32 which) {
    static const unsigned short of_pair[8] = {of, cf, zf, cf | zf, sf, pf, sf | of, sf | of | zf};
    return of_pair[which >> 1];
}

void maker::spill() {
    store(flags);
    flags.kind = made::in_state;
}

// first - operand
static void subtract(maker &m, const record &r, u32 to) {
    if (!r.first.reg) {
        subfic(m.c, to, r.operand.reg, r.first.number);
    } else if (r.operand.reg) {
        subf(m.c, to, r.operand.reg, r.first.reg);
    } else {
        m.add_constant(to, r.first.reg, -s64{r.operand.number});
    }
}

u32 maker::result() {
    if (!flags.has_result) {
        const u32 to = slot();
        if (flags.kind == made::in_state) {              // slot() has made room by storing it: cannot be, see slot()
            wrong = true;
            return to;
        }
        subtract(*this, flags, to);
        flags.result = source::of(to);
        flags.has_result = true;
    } else if (!flags.result.reg) {
        const u32 to = temporary();
        constant(c, to, u64(s64{flags.result.number}));
        return to;
    }
    return flags.result.reg;
}

// The compare whose "equal" says that the product fits its size.
void maker::compare_overflow(const record &r) {
    const bool is_signed = r.bits.number == 1;
    const u32 size = r.size, before = temporaries, whole = temporary(), upper = temporary();
    u32 a = r.operand.reg, by = r.first.reg;
    if (!by) {
        by = temporary();
        constant(c, by, u64(s64{r.first.number}));
    }
    if (size == 64) {
        if (is_signed) {
            mulhd(c, upper, a, by);
            mulld(c, whole, a, by);
            sradi(c, whole, whole, 63);
            cmpd(c, 0, upper, whole);
        } else {
            mulhdu(c, upper, a, by);
            cmpdi(c, 0, upper, 0);
        }
    } else if (is_signed) {
        if (size < 32) {
            signs(a, size, whole);
            signs(by, size, upper);
            a = whole;
            by = upper;
        }
        mullw(c, whole, a, by);
        signs(whole, size, upper);
        cmpd(c, 0, upper, whole);
    } else {
        zeros(a, size, false, whole);
        zeros(by, size, false, upper);
        mulld(c, whole, whole, upper);
        srdi(c, upper, whole, size);
        cmpdi(c, 0, upper, 0);
    }
    temporaries = before;
}

// CF and OF of a shift by a constant
void maker::shift_bits(const record &r, u32 to) {
    const u32 n = u32(r.bits.number), size = r.size, v = r.operand.reg;
    if (r.kind == made::shl) {
        if (n <= size)
            move_bit(to, v, size - n, 0);
        else
            li(c, to, 0);
        if (n == 1) {                                    // the bit that is the highest now, against CF
            const u32 t = temporary();
            sldi(c, t, v, 1);
            xor_(c, t, t, v);
            insert_bit(to, t, size - 1, at_of);
        }
    } else if (r.kind == made::shr) {
        if (n <= size)
            move_bit(to, v, n - 1, 0);
        else
            li(c, to, 0);
        if (n == 1)
            insert_bit(to, v, size - 1, at_of);
    } else {
        move_bit(to, v, (n <= size ? n : size) - 1, 0);
    }
}

// CF, AF and OF of inc and dec
void maker::step_bits(const record &r, u32 to) {
    const u32 before = temporary(), t = temporary(), now = r.result.reg;
    const bool up = r.kind == made::inc;
    addi(c, before, now, up ? -1 : 1);
    xor_(c, t, before, now);
    move_bit(to, t, at_af, at_af);
    if (up)
        andc(c, t, now, before);
    else
        andc(c, t, before, now);
    insert_bit(to, t, r.size - 1, at_of);
    if (r.bits.reg)
        or_(c, to, to, r.bits.reg);
    else if (r.bits.number)
        ori(c, to, to, 1);
}

void maker::store(const record &r) {
    if (r.kind == made::in_state || r.stored)
        return;
    const u32 before = temporaries;
    auto put = [&](source s, s64 at) {
        if (!s.reg)
            constant(c, 0, u64(s64{s.number}));
        std(c, s.reg, at, state_register);
    };
    auto put_kind = [&](u32 kind) {
        li(c, 0, kind == flags_plain ? 0 : kind | u32{r.size} << 8);
        std(c, 0, at_kind, state_register);
    };
    switch (r.kind) {
    case made::add:
    case made::sub: {
        source value = r.result;
        if (!r.has_result) {
            value = source::of(temporary());
            subtract(*this, r, value.reg);
        }
        put_kind(r.kind == made::add ? flags_add : flags_sub);
        put(value, at_result);
        put(r.operand, at_operand);
        put(r.bits, at_bits);
        break;
    }
    case made::result:
        put_kind(flags_result);
        put(r.result, at_result);
        put(r.bits, at_bits);
        break;
    case made::plain:
        put_kind(flags_plain);
        put(r.bits, at_bits);
        break;
    case made::inc:
    case made::dec:
    case made::shl:
    case made::shr:
    case made::sar: {
        const u32 bits = temporary();
        if (r.kind == made::inc || r.kind == made::dec)
            step_bits(r, bits);
        else
            shift_bits(r, bits);
        put_kind(flags_result);
        put(r.result, at_result);
        put(source::of(bits), at_bits);
        break;
    }
    case made::multiply: {
        if (condition_held)
            wrong = true;
        compare_overflow(r);
        const u32 t = temporary();
        li(c, t, cf | of);
        isel(c, t, 0, t, is_eq);
        put_kind(flags_plain);
        put(source::of(t), at_bits);
        break;
    }
    case made::carry:                                    // through the routine, which takes r3 to r12
        if (condition_held || before || taken)
            wrong = true;
        if (r.bits.reg)
            std(c, r.bits.reg, frame_free, 1);
        bl(c, j.at.flags);
        forget_vectors();
        if (r.bits.reg) {
            ld(c, 4, frame_free, 1);
            rldimi(c, 3, 4, 0, 63);
        } else {
            rldicr(c, 3, 3, 0, 62);
            if (r.bits.number)
                ori(c, 3, 3, 1);
        }
        std(c, 3, at_bits, state_register);
        break;
    default:
        break;
    }
    temporaries = before;
}

void maker::set_result(u32 size, source result, source bits) {
    flags = {made::result, u8(size), true, false, false, result, source::of_number(0), bits, source::of_number(0)};
}

void maker::set_word(u32 reg) {
    flags = {made::plain, 64, false, false, false, source::of_number(0), source::of_number(0), source::of(reg), source::of_number(0)};
}

u32 maker::word() {
    if (flags.kind == made::plain) {
        if (!flags.bits.reg) {
            const int number = flags.bits.number;
            const u32 s = slot();
            constant(c, s, u64(s64{number}));
            set_word(s);
        }
        taken |= 1u << flags.bits.reg;
        return flags.bits.reg;
    }
    if (temporaries || taken || condition_held)
        wrong = true;
    const bool there = flags.kind == made::carry;
    spill();
    if (!there)
        bl(c, j.at.flags);
    forget_vectors();
    const u32 s = slot();
    mr(c, s, 3);
    set_word(s);
    flags.stored = true;
    return s;
}

source maker::carry() {
    const record &r = flags;
    const u32 size = r.size;
    switch (r.kind) {
    case made::inc:
    case made::dec:
    case made::carry:
        if (r.bits.reg)
            taken |= 1u << r.bits.reg;                   // it outlives this record
        return r.bits;
    case made::result:
    case made::plain: {
        if (!r.bits.reg)
            return source::of_number(r.bits.number & 1);
        const u32 from = r.bits.reg, s = slot();
        clear_above(c, s, from, 1);
        return source::of(s, true);
    }
    case made::shl:
    case made::shr:
    case made::sar: {
        const record now = r;
        const u32 s = slot();
        const u32 n = u32(now.bits.number), v = now.operand.reg;
        if (now.kind == made::sar)
            move_bit(s, v, (n <= size ? n : size) - 1, 0);
        else if (n > size)
            li(c, s, 0);
        else
            move_bit(s, v, now.kind == made::shl ? size - n : n - 1, 0);
        return source::of(s, true);
    }
    case made::add:
    case made::sub: {
        const bool add_ = r.kind == made::add;
        record now = r;
        const u32 before = temporaries;
        if (!add_ && !now.has_result && now.first.reg) {     // cmp: the borrow of first - operand
            const u32 s = slot();
            if (size == 64 && now.operand.reg) {
                subfc(c, 0, now.operand.reg, now.first.reg);
                subfe(c, s, s, s);
                neg(c, s, s);
                return source::of(s, true);
            }
            u32 b_ = now.operand.reg;
            if (!b_) {
                b_ = temporary();
                constant(c, b_, u64(s64{now.operand.number}));
            }
            if (size == 64) {
                subfc(c, 0, b_, now.first.reg);
                subfe(c, s, s, s);
                neg(c, s, s);
            } else {
                const u32 x = zeros(now.first.reg, size, now.first.clean), y = zeros(b_, size, now.operand.clean);
                subf(c, s, y, x);
                srdi(c, s, s, 63);
            }
            temporaries = before;
            return source::of(s, true);
        }
        const u32 whole = result();
        now = flags;
        const u32 s = slot();
        if (flags.kind == made::in_state) {
            wrong = true;
            return source::of(s, true);
        }
        u32 b_ = now.operand.reg;
        if (!b_) {
            b_ = temporary();
            constant(c, b_, u64(s64{now.operand.number}));
        }
        const bool in = now.bits.reg || now.bits.number;
        u32 in_ = now.bits.reg;
        if (in && !in_) {
            in_ = temporary();
            li(c, in_, now.bits.number);
        }
        if (size == 64) {
            if (add_) {                                  // the borrow of result - operand - carry
                if (in) {
                    subfic(c, 0, in_, 0);
                    subfe(c, 0, b_, whole);
                } else {
                    subfc(c, 0, b_, whole);
                }
                subfe(c, s, s, s);
                neg(c, s, s);
            } else {                                     // the carry of result + operand + borrow
                if (in) {
                    li(c, s, -1);
                    addc(c, 0, s, in_);                  // CA = in
                    adde(c, 0, whole, b_);
                } else {
                    addc(c, 0, whole, b_);
                }
                li(c, s, 0);
                adde(c, s, s, s);
            }
        } else {
            const u32 x = zeros(whole, size, now.result.clean || (whole >= first_guest && clean(whole, size))), y = zeros(b_, size, now.operand.clean);
            if (add_)
                subf(c, s, y, x);
            else
                add(c, s, y, x);
            if (in && add_)
                subf(c, s, in_, s);
            else if (in)
                add(c, s, s, in_);
            move_bit(s, s, add_ ? 63 : size, 0);
        }
        temporaries = before;
        return source::of(s, true);
    }
    case made::multiply: {
        const record now = r;
        const u32 s = slot(), before = temporaries;
        compare_overflow(now);
        li(c, s, 1);
        isel(c, s, 0, s, is_eq);
        temporaries = before;
        return source::of(s, true);
    }
    case made::in_state:
        break;
    }
    if (temporaries || taken || condition_held)
        wrong = true;
    bl(c, j.at.carry);
    forget_vectors();
    const u32 s = slot();
    clear_above(c, s, 3, 1);
    return source::of(s, true);
}

void maker::set_carry(source bit) {
    flags = {made::carry, 64, false, false, false, source::of_number(0), source::of_number(0), bit, source::of_number(0)};
}

// a against b, both with anything above `size` bits, in the first field.
void maker::compare(source a, source by, bool is_signed, u32 size) {
    const u32 before = temporaries;
    auto in_register = [&](source s) -> u32 {
        if (s.reg)
            return s.reg;
        const u32 t = temporary();
        constant(c, t, u64(s64{s.number}));
        return t;
    };
    u32 x = in_register(a);
    if (size < 32) {
        x = is_signed ? signs(x, size) : zeros(x, size, a.clean);
        if (!by.reg) {
            const s64 n = is_signed ? (size == 8 ? s64{(signed char)by.number} : s64{short(by.number)}) : s64(u32(by.number) & ((1u << size) - 1));
            if (is_signed)
                cmpdi(c, 0, x, n);
            else
                cmpldi(c, 0, x, n);
        } else {
            const u32 y = is_signed ? signs(by.reg, size) : zeros(by.reg, size, by.clean);
            cmpd(c, 0, x, y);
        }
    } else if (!by.reg && is_signed && by.number == short(by.number)) {
        size == 64 ? cmpdi(c, 0, x, by.number) : cmpwi(c, 0, x, by.number);
    } else if (!by.reg && !is_signed && u32(by.number) < 0x10000) {
        size == 64 ? cmpldi(c, 0, x, by.number) : cmplwi(c, 0, x, by.number);
    } else {
        const u32 y = in_register(by);
        if (size == 64)
            is_signed ? cmpd(c, 0, x, y) : cmpld(c, 0, x, y);
        else
            is_signed ? cmpw(c, 0, x, y) : cmplw(c, 0, x, y);
    }
    temporaries = before;
}

condition maker::word_holds(u32 reg, u32 which) {
    const u32 mask = read_by_condition(which);
    if (which >= 12) {                                   // SF against OF, and ZF
        const u32 t = temporary();
        move_bit(t, reg, at_of, at_sf);
        xor_(c, t, t, reg);
        andi_(c, 0, t, which >= 14 ? sf | zf : u32{sf});
        temporaries--;
    } else {
        andi_(c, 0, reg, mask);
    }
    return {is_eq, bool(which & 1)};
}

condition maker::holds(u32 which) {
    const bool turned = which & 1;
    enum { o = 0, b_ = 2, e = 4, be = 6, s = 8, p = 10, l = 12, le = 14 };
    const u32 w = which & ~1u;
    auto when = [&](u32 bit, bool set) { return condition{u8(bit), set != turned}; };
    auto never = [&](bool but) {                         // `but`: always
        crxor(c, 0, 0, 0);
        return when(is_lt, !but);
    };
    const u32 size = flags.size;
    const u32 before = temporaries;
    condition found;
    const bool plain_sub = flags.kind == made::sub && !flags.bits.reg && !flags.bits.number;
    const bool logic = flags.kind == made::result && !flags.bits.reg && !flags.bits.number;
    if (plain_sub && w != o && w != s && w != p && !(w == e && !flags.has_first)) {
        source a = flags.first;
        if (!flags.has_first) {
            a = flags.result;
            if (flags.operand.reg) {
                a = source::of(temporary());
                add(c, a.reg, flags.result.reg, flags.operand.reg);
            } else if (flags.operand.number) {
                a = source::of(temporary());
                add_constant(a.reg, flags.result.reg, flags.operand.number);
            }
        }
        compare(a, flags.operand, w == l || w == le || (w == e && !flags.operand.reg && flags.operand.number < 0), size);
        found = w == e ? when(is_eq, true) : w == b_ || w == l ? when(is_lt, true) : when(is_gt, false);
        temporaries = before;
        return found;
    }
    switch (flags.kind) {
    case made::add:
    case made::sub:
    case made::result:
    case made::inc:
    case made::dec:
    case made::shl:
    case made::shr:
    case made::sar:
        if (w == e || (w == be && logic)) {
            const u32 r = result();
            if (size < 32 && !flags.result.clean)
                andi_(c, 0, r, (1u << size) - 1);
            else
                compare(source::of(r, true), source::of_number(0), false, size);
            found = when(is_eq, true);
        } else if (w == s || (w == l && logic)) {
            const u32 r = result();
            if (size < 32) {
                andi_(c, 0, r, 1u << (size - 1));
                found = when(is_eq, false);
            } else {
                compare(source::of(r), source::of_number(0), true, size);
                found = when(is_lt, true);
            }
        } else if (w == le && logic) {
            compare(source::of(result()), source::of_number(0), true, size);
            found = when(is_gt, false);
        } else if (w == p) {
            const u32 r = result(), t = temporary();
            popcntb(c, t, r);
            andi_(c, 0, t, 1);
            found = when(is_eq, true);
        } else if (w == o && logic) {
            return never(false);
        } else if ((w == l || w == le) && flags.kind == made::dec) {
            const u32 r = result(), t = temporary();
            addi(c, t, r, 1);
            compare(source::of(t), source::of_number(1), true, size);
            found = w == l ? when(is_lt, true) : when(is_gt, false);
        } else if (w == b_) {
            if (flags.kind == made::add && !flags.bits.reg && !flags.bits.number && flags.result.reg) {
                compare(flags.result, flags.operand, false, size);
                found = when(is_lt, true);
            } else {
                const source cf_ = carry();
                if (!cf_.reg)
                    return never(cf_.number);
                cmpldi(c, 0, cf_.reg, 0);
                found = when(is_eq, false);
            }
        } else {
            found = word_holds(word(), which);
        }
        break;
    case made::multiply:
        if (w == o || w == b_) {
            compare_overflow(flags);
            found = when(is_eq, false);
        } else {
            found = word_holds(word(), which);
        }
        break;
    case made::carry:
        if (w == b_) {
            if (!flags.bits.reg)
                return never(flags.bits.number);
            cmpldi(c, 0, flags.bits.reg, 0);
            found = when(is_eq, false);
            break;
        }
        [[fallthrough]];
    default:
        found = word_holds(word(), which);
    }
    temporaries = before;
    return found;
}

}  // namespace p18
