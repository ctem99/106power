// The JIT's family `shifts`: shifts, rotates, bits and counts of bits. A count that is a constant leaves a record of the flags;
// one in a register may be 0, which changes no flag, so that the flags are put into the state block or a word at once.
#include "maker.h"

namespace p18 {

constexpr s64 at_kind = __builtin_offsetof(state, flag_kind), at_result = __builtin_offsetof(state, flag_result),
              at_bits = __builtin_offsetof(state, flag_bits);

// Reads the operand that an instruction reads and writes, and writes it. A register's bits above the size are not cleared.
struct changed {
    maker &m;
    const operand &o;
    place p;
    source before;
    changed(maker &m, const operand &o, u32 to = 0) : m(m), o(o), p{} {
        if (o.kind == memory) {
            p = m.address_of(o);
            before = source::of(to ? to : m.temporary(), true);
            m.guest_load(o.size, before.reg, p);
        } else {
            before = m.read(o, o.high ? to : 0);
        }
    }
    void write(u32 reg, bool clean) const { o.kind == memory ? m.guest_store(o.size, reg, p) : m.write(o, reg, clean); }
};

// shl, shr, sar by a constant that is not 0
static void shift(maker &m, const insn &i, u32 n) {
    code &c = m.c;
    const u32 size = i.size;
    const operand &o = i.operands[0];
    const bool from_memory = o.kind == memory;
    const changed x(m, o, m.live_after && (from_memory || o.high) ? m.slot() : 0);
    const u32 target = maker::whole_target(o);
    source v = x.before;
    if (m.live_after && !from_memory && v.reg == host_of(o.reg)) {
        const u32 s = m.slot();
        mr(c, s, v.reg);
        v.reg = u8(s);
    }
    if (target) {
        m.replace();
        m.writing(target);
    }
    const u32 r = target ? target : m.slot_or_temporary();
    bool is_clean = true;
    if (i.op == op_shl) {
        size == 32 ? rlwinm(c, r, v.reg, n, 0, 31 - n) : sldi(c, r, v.reg, n);
        is_clean = size == 32;
    } else if (i.op == op_shr) {
        if (n >= size)
            li(c, r, 0);
        else if (size == 32)
            rlwinm(c, r, v.reg, 32 - n, n, 31);
        else
            rldicl(c, r, v.reg, 64 - n, 64 - (size - n));
    } else if (size == 64) {
        sradi(c, r, v.reg, n);
    } else {
        u32 from = v.reg;
        if (size < 32)
            from = m.signs(from, size, r);
        srawi(c, r, from, n);
        is_clean = false;
        if (target)
            clear_above(c, r, r, 32);
    }
    if (target) {
        m.used_as(size, target);
    } else {
        if (from_memory)
            x.write(r, false);
        m.replace();
        if (!from_memory)
            x.write(r, false);
    }
    if (m.live_after)
        m.flags = {i.op == op_shl ? made::shl : i.op == op_shr ? made::shr : made::sar, u8(size), true, false, false,
                   source::of(r, size == 32 && (target || is_clean)), v, source::of_number(int(n)), source::of_number(0)};
}

// A shift, of one or two numbers, whose count is in a register: `n`, cut to what counts.
static void shift_by_register(maker &m, const insn &i, const operand &by) {
    code &c = m.c;
    const u32 size = i.size;
    const operand &o = i.operands[0];
    const bool two = i.op == op_shld || i.op == op_shrd, left = i.op == op_shl || i.op == op_shld, live = m.live_after;
    if (live || o.kind == memory)
        m.spill();
    else
        m.replace();
    // with nothing in the slots, they serve as temporaries here
    const u32 n = m.slot(), v = m.slot(), r = m.slot(), cf_ = m.slot();
    if (by.kind == immediate)
        li(c, n, by.value & (size == 64 ? 63 : 31));
    else
        rldicl(c, n, host_of(by.reg), 0, size == 64 ? 58 : 59);
    const changed x(m, o, v);
    const u32 t = m.temporary();
    if (two && size == 16) {                             // operand : source : operand, 16 bits each
        const u32 b_ = host_of(i.operands[1].reg);
        m.zeros(x.before.reg, 16, x.before.clean, v);
        mr(c, t, v);
        rldimi(c, t, b_, 16, 32);
        rldimi(c, t, v, 32, 16);
        if (left) {
            sld(c, r, t, n);
            m.move_bit(cf_, r, 48, 0);
            srdi(c, r, r, 32);
        } else {
            srd(c, r, t, n);
            addi(c, cf_, n, -1);
            srd(c, cf_, t, cf_);
        }
    } else {
        i.op == op_sar ? m.signs(x.before.reg, size, v) : m.zeros(x.before.reg, size, x.before.clean, v);
        // CF is the last bit that went out
        if (left && size < 64) {
            sld(c, r, v, n);
            if (live)
                m.move_bit(cf_, r, size, 0);
        } else if (left) {
            sld(c, r, v, n);
            if (live) {
                subfic(c, cf_, n, 64);
                srd(c, cf_, v, cf_);
            }
        } else {
            i.op == op_sar ? srad(c, r, v, n) : srd(c, r, v, n);
            if (live) {
                addi(c, cf_, n, -1);
                srd(c, cf_, v, cf_);
            }
        }
        if (two) {                                       // the bits that come in: none for a count of 0
            subfic(c, t, n, s64(size));
            const u32 b_ = m.zeros(host_of(i.operands[1].reg), size, false);
            left ? srd(c, t, b_, t) : sld(c, t, b_, t);
            or_(c, r, r, t);
        }
    }
    if (size == 32 && (o.kind != gpr || left || i.op != op_shr))
        clear_above(c, r, r, 32);
    if (o.kind == memory)
        x.write(r, true);
    if (live) {                                          // OF only for a count of 1, and never for sar
        clear_above(c, cf_, cf_, 1);
        const u32 bits = m.temporary();
        mr(c, bits, cf_);
        if (i.op != op_sar) {
            if (left && !two) {
                m.move_bit(t, r, size - 1, 0);
                xor_(c, t, t, cf_);
            } else if (two) {
                xor_(c, t, v, r);
                m.move_bit(t, t, size - 1, 0);
            } else {
                m.move_bit(t, v, size - 1, 0);
            }
            rlwimi(c, bits, t, at_of, 31 - at_of, 31 - at_of);
            cmpdi(c, 0, n, 1);
            isel(c, bits, bits, cf_, is_eq);
        }
        cmpdi(c, 0, n, 0);
        const u32 over = c.at;
        bc(c, is_eq, true, over);
        li(c, 0, s64(flags_result | size << 8));
        std(c, 0, at_kind, state_register);
        std(c, r, at_result, state_register);
        std(c, bits, at_bits, state_register);
        if (!c.full)
            c.base[over] = condition_word(over, c.at, is_eq, true);
    }
    if (o.kind != memory)
        x.write(r, size == 32);
}

// shld, shrd by a constant that is not 0, when no flag is needed
static void shift_two(maker &m, const insn &i, u32 n) {
    code &c = m.c;
    const changed x(m, i.operands[0]);
    const u32 a = x.before.reg, b_ = host_of(i.operands[1].reg), t = m.temporary();
    if (i.size == 64) {
        const bool left = i.op == op_shld;
        srdi(c, t, left ? b_ : a, left ? 64 - n : n);
        left ? rldimi(c, t, a, n, 0) : rldimi(c, t, b_, 64 - n, 0);
    } else if (i.op == op_shld) {
        rlwinm(c, t, b_, n, 32 - n, 31);
        rlwimi(c, t, a, n, 0, 31 - n);
    } else {
        rlwinm(c, t, a, 32 - n, n, 31);
        rlwimi(c, t, b_, 32 - n, 0, n - 1);
    }
    x.write(t, i.size == 32);
}

// CF and OF of a rotate by `n`, or by what counts of the register `by`, added to the flags from before in `old`. OF changes for
// a count of 1 and nothing for 0. Only `result` and `cf_`, the first two temporaries, are still needed then.
static void rotate_flags(maker &m, u32 old, u32 result, u32 size, bool left, u32 cf_, u32 n, u32 by) {
    code &c = m.c;
    m.temporaries = 2;
    const u32 w = m.slot();
    mr(c, w, old);
    rlwimi(c, w, cf_, 0, 31, 31);
    if (by || n == 1) {
        const u32 t = m.temporary(), with = by ? m.slot() : w;
        m.move_bit(t, result, size - 1, 0);
        if (left) {
            xor_(c, t, t, cf_);
        } else {
            m.move_bit(0, result, size - 2, 0);
            xor_(c, t, t, 0);
        }
        if (by)
            mr(c, with, w);
        rlwimi(c, with, t, at_of, 31 - at_of, 31 - at_of);
        if (by) {
            clear_above(c, t, by, size == 64 ? 6 : 5);
            cmpdi(c, 0, t, 1);
            isel(c, w, with, w, is_eq);
            cmpdi(c, 0, t, 0);
            isel(c, w, old, w, is_eq);
        }
    }
    m.set_word(w);
}

// rol, ror
static void rotate(maker &m, const insn &i, u32 n, u32 by) {
    code &c = m.c;
    const u32 size = i.size;
    const bool left = i.op == op_rol, whole = by || n == 1;      // the count may change OF too
    u32 old = 0;
    if (m.live_after && whole)
        old = m.word();
    else if (m.others_live())
        m.spill();
    const u32 r = m.temporary(), cf_ = m.temporary();
    const changed x(m, i.operands[0]);
    u32 v = x.before.reg;
    if (size < 32) {                                     // repeated over 32 bits, which a rotate then turns as one
        const u32 t = i.operands[0].kind == memory ? v : m.temporary();
        m.zeros(v, size, x.before.clean, t);
        if (size == 8)
            rlwimi(c, t, t, 8, 16, 23);
        rlwimi(c, t, t, 16, 0, 15);
        v = t;
    }
    if (by) {
        u32 turn = by;                                   // the instructions take what counts of it
        if (!left) {
            neg(c, 0, by);
            turn = 0;
        }
        size == 64 ? rldcl(c, r, v, turn, 0) : rlwnm(c, r, v, turn, 0, 31);
    } else if (size == 64) {
        rldicl(c, r, v, left ? n : 64 - n, 0);
    } else {
        rlwinm(c, r, v, (left ? n : 32 - n) & 31, 0, 31);
    }
    if (i.operands[0].kind == memory)
        x.write(r, true);
    if (m.live_after && whole) {
        m.move_bit(cf_, r, left ? 0 : size - 1, 0);
        rotate_flags(m, old, r, size, left, cf_, n, by);
    } else if (m.live_after) {
        const u32 bit = m.slot();
        m.move_bit(bit, r, left ? 0 : size - 1, 0);
        m.set_carry(source::of(bit, true));
    }
    if (i.operands[0].kind != memory)
        x.write(r, size == 32);
}

// rcl, rcr: a rotate of one bit more, CF. `n` is the masked count, when `by` is 0.
static void rotate_with_carry(maker &m, const insn &i, u32 n, u32 by) {
    code &c = m.c;
    const u32 size = i.size;
    const bool left = i.op == op_rcl, live = m.live_after;
    u32 in, old = 0;                                     // CF as 0 or 1, and all flags
    if (live) {
        old = m.word();
        in = m.slot();
        clear_above(c, in, old, 1);
    } else {
        const source s = m.carry();
        in = s.reg;
        if (!in) {
            in = m.slot();
            li(c, in, s.number);
        }
    }
    const u32 r = m.temporary(), t = m.temporary();      // t: CF in the end
    const changed x(m, i.operands[0]);
    if (!by && size >= 32 && n == 1) {
        const u32 v = x.before.reg;
        m.move_bit(t, v, left ? size - 1 : 0, 0);
        if (left) {
            sldi(c, r, v, 1);
            or_(c, r, r, in);
            if (size == 32)
                clear_above(c, r, r, 32);
        } else {
            size == 32 ? rlwinm(c, r, v, 31, 1, 31) : srdi(c, r, v, 1);
            size == 32 ? rlwimi(c, r, in, 31, 0, 0) : rldimi(c, r, in, 63, 0);
        }
    } else if (size == 64) {
        const u32 v = x.before.reg, rest = m.temporary();
        by ? clear_above(c, 0, by, 6) : li(c, 0, n);     // the count
        subfic(c, rest, 0, 64);                          // a shift by 64 or more gives 0
        if (left) {
            srdi(c, t, v, 1);
            srd(c, t, t, rest);
            sld(c, r, v, 0);
            or_(c, r, r, t);
            subfic(c, t, rest, 63);
            sld(c, t, in, t);
            or_(c, r, r, t);
            srd(c, t, v, rest);
        } else {
            sldi(c, t, v, 1);
            sld(c, t, t, rest);
            srd(c, r, v, 0);
            or_(c, r, r, t);
            sld(c, t, in, rest);
            or_(c, r, r, t);
            subfic(c, t, rest, 63);
            srd(c, t, v, t);
        }
        clear_above(c, t, t, 1);
    } else {
        const u32 v = m.zeros(x.before.reg, size, x.before.clean, i.operands[0].kind == memory ? x.before.reg : m.temporary());
        const u32 turn = m.temporary();
        rldimi(c, v, in, size, 63 - size);
        if (!by) {
            li(c, turn, size < 32 ? n % (size + 1) : n);
        } else if (size == 32) {
            clear_above(c, turn, by, 5);
        } else {                                         // modulo 9 or 17
            clear_above(c, 0, by, 5);
            li(c, t, size + 1);
            divwu(c, turn, 0, t);
            mullw(c, turn, turn, t);
            subf(c, turn, turn, 0);
        }
        subfic(c, t, turn, size + 1);
        if (left) {
            srd(c, t, v, t);
            sld(c, r, v, turn);
        } else {
            sld(c, t, v, t);
            srd(c, r, v, turn);
        }
        or_(c, r, r, t);
        m.move_bit(t, r, size, 0);
        if (size == 32)
            clear_above(c, r, r, 32);
    }
    if (i.operands[0].kind == memory)
        x.write(r, true);
    if (live)
        rotate_flags(m, old, r, size, left, t, n, by);
    if (i.operands[0].kind != memory)
        x.write(r, size == 32);
}

// bt, bts, btr, btc
static void bit(maker &m, const insn &i) {
    code &c = m.c;
    const operand &to = i.operands[0], &by = i.operands[1];
    const u32 size = i.size, log = size == 64 ? 6 : size == 32 ? 5 : 4;
    const bool locked = i.prefixes & prefix_lock;
    if (locked || m.others_live())
        m.spill();
    const u32 carry_bit = m.live_after ? m.slot() : m.temporary(), kept = m.temporaries;
    const u32 n = u32(by.value) & (size - 1);
    const bool constant_ = by.kind == immediate;
    place p{};
    u32 v = host_of(to.reg);
    if (to.kind == memory) {
        if (constant_) {
            p = m.address_of(to);
        } else {                                         // the number of the bit goes on over the operands before and after
            const u32 t = m.temporary(), distance = m.temporary();
            m.sum(to, t);
            const u32 whole = m.signs(host_of(by.reg), size, distance);
            sradi(c, distance, whole, log);
            sldi(c, distance, distance, log - 3);
            if (i.address_size == 32) {
                add(c, t, t, distance);
                clear_above(c, t, t, 32);
                p = {0, u8(t), false, 0};
            } else {
                p = {u8(t), u8(distance), false, 0};
            }
            if (maker::based(to)) {
                if (p.a)
                    add(c, t, t, distance);
                ld(c, distance, maker::base_of(to), state_register);
                p = {u8(t), u8(distance), false, 0};
            }
        }
        if (locked)
            m.hold(p, size, kept);
        v = m.temporary();
        m.update_load(size, v, p);
    }
    u32 r = v;
    if (i.op != op_bt)
        r = m.temporary();
    if (!constant_) {
        clear_above(c, 0, host_of(by.reg), log);         // r0: the count of the shifts below
        srd(c, carry_bit, v, 0);
        clear_above(c, carry_bit, carry_bit, 1);
    } else {
        m.move_bit(carry_bit, v, n, 0);
    }
    if (i.op != op_bt) {
        if (constant_ && n < 32 && i.op != op_btr) {
            const u32 low = n < 16 ? 1u << n : 0, high = n < 16 ? 0 : 1u << (n - 16);
            if (i.op == op_bts)
                low ? ori(c, r, v, low) : oris(c, r, v, high);
            else
                low ? xori(c, r, v, low) : xoris(c, r, v, high);
        } else {
            li(c, r, 1);
            if (constant_)
                sldi(c, r, r, n);
            else
                sld(c, r, r, 0);
            i.op == op_bts ? or_(c, r, v, r) : i.op == op_btr ? andc(c, r, v, r) : xor_(c, r, v, r);
        }
        if (to.kind == memory)
            m.update_store(size, r, p);
        else
            m.write(to, r);
    }
    if (m.live_after)
        m.set_carry(source::of(carry_bit, true));
}

// bsf, bsr, popcnt
static void counts(maker &m, const insn &i) {
    code &c = m.c;
    const u32 size = i.size, target = host_of(i.operands[0].reg);
    const source s = m.read(i.operands[1]);
    const u32 v = m.zeros(s.reg, size, s.clean), t = m.temporary();
    m.replace();
    const u32 w = m.live_after ? m.slot() : 0;
    if (i.op == op_popcnt) {
        popcntd(c, t, v);
        if (w) {
            cntlzd(c, w, t);                             // 64 only for 0, and that is ZF's bit
            m.move_bit(w, w, at_zf, at_zf);
        }
        m.write(i.operands[0], t, true);
    } else {
        if (i.op == op_bsf) {
            neg(c, t, v);
            and_(c, t, t, v);
            cntlzd(c, t, t);
        } else {
            cntlzd(c, t, v);
        }
        subfic(c, t, t, 63);
        cmpdi(c, 0, v, 0);
        if (w) {
            const u32 zero = m.temporary();
            popcntb(c, w, t);
            rlwinm(c, w, w, at_pf, 31 - at_pf, 31 - at_pf);
            xori(c, w, w, pf);
            li(c, zero, zf | pf);
            isel(c, w, zero, w, is_eq);
        }
        m.condition_held = true;
        m.writing(target);
        if (size == 16) {
            isel(c, t, target, t, is_eq);
            rldimi(c, target, t, 0, 48);
        } else {
            isel(c, target, target, t, is_eq);
        }
    }
    if (w)
        m.set_word(w);
}

bool maker::shifts() {
    const operand &by = i->operands[i->count - 1];
    const bool constant_ = by.kind == immediate;
    const u32 n = constant_ ? u32(by.value) & (i->size == 64 ? 63 : 31) : 0;
    switch (i->op) {
    case op_shl:
    case op_shr:
    case op_sar:
        if (constant_ && n) {
            shift(*this, *i, n);
            return true;
        }
        break;
    case op_shld:
    case op_shrd:
        if (constant_ && n && !live_after && i->size >= 32) {
            shift_two(*this, *i, n);
            return true;
        }
        break;
    case op_rol:
    case op_ror:
        if (constant_ && !n)
            break;
        rotate(*this, *i, n, constant_ ? 0 : host_of(by.reg));
        return true;
    case op_rcl:
    case op_rcr:
        if (constant_ && !n)
            break;
        rotate_with_carry(*this, *i, n, constant_ ? 0 : host_of(by.reg));
        return true;
    case op_bt:
    case op_bts:
    case op_btr:
    case op_btc:
        bit(*this, *i);
        return true;
    case op_bsf:
    case op_bsr:
    case op_popcnt:
        counts(*this, *i);
        return true;
    default:
        return false;
    }
    if (constant_ && !n) {                               // the operand is written with what it had
        const changed x(*this, i->operands[0]);
        x.write(x.before.reg, x.before.clean);
        return true;
    }
    shift_by_register(*this, *i, by);
    return true;
}

}  // namespace p18
