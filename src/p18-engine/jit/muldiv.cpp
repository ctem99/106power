// The JIT's family `muldiv`. What a compiler puts before a divide, a clear of rDX or its sign, makes it a divide of one word;
// else rDX is looked at while the program runs, and only a number that needs both goes to the routine.
#include "maker.h"

namespace p18 {

static void multiply(maker &m, const insn &i) {
    code &c = m.c;
    const u32 size = i.size;
    const bool is_signed = i.op == op_imul, live = m.live_after;
    if (i.count == 1) {                                  // rDX:rAX, or AX
        const operand &o = i.operands[0];
        const bool changes = o.kind == gpr && (o.reg == 0 || o.reg == 2);
        source by = m.read(o, live && (o.kind == memory || o.high) ? m.slot() : 0);
        u32 a = rax;
        m.replace();
        if (live) {
            a = m.slot();
            mr(c, a, rax);
            if (changes && !o.high) {
                const u32 s = m.slot();
                mr(c, s, by.reg);
                by.reg = u8(s);
            }
        }
        if (size == 64) {
            const u32 low = m.temporary();
            mulld(c, low, rax, by.reg);
            const u32 b_ = by.reg;
            m.writing(rdx);
            is_signed ? mulhd(c, rdx, rax, b_) : mulhdu(c, rdx, rax, b_);
            m.writing(rax);
            mr(c, rax, low);
        } else {
            const u32 t = m.temporary();
            if (is_signed && size == 32) {
                mullw(c, t, rax, by.reg);
            } else {
                const u32 u = is_signed ? m.signs(by.reg, size) : m.zeros(by.reg, size, by.clean);
                is_signed ? m.signs(rax, size, t) : m.zeros(rax, size, false, t);
                is_signed ? mullw(c, t, t, u) : mulld(c, t, t, u);
            }
            if (size == 8) {
                m.write_guest(0, 16, t);
            } else {
                m.write_guest(0, size, t);
                srdi(c, t, t, size);
                m.write_guest(2, size, t, size == 32);
            }
        }
        if (live)
            m.flags = {made::multiply, u8(size), false, true, false, source::of_number(0), source::of(a), source::of_number(is_signed), by};
        return;
    }
    const operand &to = i.operands[0], &x = i.operands[i.count - 2], &y = i.operands[i.count - 1];
    source a = m.read(x, live && x.kind == memory ? m.slot() : 0), b_ = m.read(y, live && y.kind == memory ? m.slot() : 0);
    m.replace();
    const u32 target = host_of(to.reg);
    if (live) {
        u32 copy = 0;
        source *const both[] = {&a, &b_};
        for (source *s : both)
            if (s->reg == target) {
                if (!copy) {
                    copy = m.slot();
                    mr(c, copy, target);
                }
                s->reg = u8(copy);
            }
    }
    m.writing(target);
    const u32 r = size == 16 ? m.temporary() : target;
    if (!b_.reg && b_.number == short(b_.number)) {
        mulli(c, r, a.reg, b_.number);
    } else {
        u32 by = b_.reg;
        if (!by) {
            constant(c, 0, u64(s64{b_.number}));
            by = 0;
        }
        size == 64 ? mulld(c, r, a.reg, by) : mullw(c, r, a.reg, by);
    }
    if (size == 32)
        clear_above(c, r, r, 32);
    if (size == 16)
        rldimi(c, target, r, 0, 48);
    m.used_as(size, target);
    if (live)
        m.flags = {made::multiply, u8(size), false, true, false, source::of_number(0), a, source::of_number(1), b_};
}

static void divide(maker &m, const insn &i) {
    code &c = m.c;
    const u32 size = i.size;
    const operand &o = i.operands[0];
    const bool is_signed = i.op == op_idiv;
    const bool no_upper = !is_signed && size > 8 && (m.zero_registers >> rdx & 1), extended = is_signed && m.extended == size;
    if (size == 64 && !no_upper && !extended) {
        m.spill();                                       // for the routine
        const u32 d = m.read(o).reg, t = m.temporary();
        const u32 q = m.slot(), r = m.slot();
        if (is_signed) {
            sradi(c, t, rax, 63);
            cmpd(c, 0, t, rdx);
        } else {
            cmpdi(c, 0, rdx, 0);
        }
        m.forget_vectors();
        stub &s = m.otherwise(stub::divide, is_eq, false);
        s.value = u8(d);
        s.size = is_signed;
        const u32 number = m.nstubs - 1;
        cmpdi(c, 0, d, 0);
        m.trap_if(is_eq, true, 0);
        if (is_signed) {
            rldicl(c, t, rax, 1, 0);
            xori(c, t, t, 1);
            orc(c, t, t, d);
            cmpdi(c, 0, t, 0);
            m.trap_if(is_eq, true, 0);
        }
        is_signed ? divd(c, q, rax, d) : divdu(c, q, rax, d);
        mulld(c, r, q, d);
        subf(c, r, r, rax);
        m.writing(rax);
        m.writing(rdx);
        mr(c, rax, q);
        mr(c, rdx, r);
        m.stubs[number].back = c.at;
        return;
    }
    const u32 own = m.temporary();
    const source s = m.read(o, own);
    m.temporaries = 1;                                   // the address is done with
    const u32 to = s.reg == own ? own : 0, d = is_signed ? m.signs(s.reg, size, to) : m.zeros(s.reg, size, s.clean, to);
    u32 n;                                               // the dividend, one word
    if (size == 8) {
        n = is_signed ? m.signs(rax, 16) : m.zeros(rax, 16, false);
    } else if (size == 64) {
        n = rax;
    } else if (no_upper) {
        n = m.zeros(rax, size, false);
    } else if (extended) {
        n = m.signs(rax, size);
    } else {
        n = m.temporary();
        m.zeros(rax, size, false, n);
        rldimi(c, n, rdx, size, size == 32 ? 0 : 32);
        if (is_signed && size == 16)
            extsw(c, n, n);
    }
    const u32 q = m.temporary(), r = m.temporary();
    if (!is_signed) {
        if (no_upper || size == 64) {
            cmpdi(c, 0, d, 0);
            m.trap_if(is_eq, true, 0);
        } else {
            srdi(c, q, n, size);
            cmpld(c, 0, q, d);                           // d = 0 too
            m.trap_if(is_lt, false, 0);
        }
        size == 64 || (size == 32 && !no_upper) ? divdu(c, q, n, d) : divwu(c, q, n, d);
    } else {
        cmpdi(c, 0, d, 0);
        m.trap_if(is_eq, true, 0);
        if (size == 64) {                                // the lowest number by -1
            rldicl(c, q, n, 1, 0);
            xori(c, q, q, 1);
            orc(c, q, q, d);
            cmpdi(c, 0, q, 0);
            m.trap_if(is_eq, true, 0);
            divd(c, q, n, d);
        } else if (size == 32 && extended) {
            xoris(c, q, n, 0x8000);
            orc(c, q, q, d);
            cmpwi(c, 0, q, 0);
            m.trap_if(is_eq, true, 0);
            divw(c, q, n, d);
        } else {
            if (size == 32) {
                xoris(c, q, rdx, 0x8000);
                cmpwi(c, 0, q, 0);
                m.trap_if(is_eq, true, 0);
            }
            divd(c, q, n, d);
            m.signs(q, size, r);
            cmpd(c, 0, r, q);
            m.trap_if(is_eq, false, 0);
        }
    }
    mulld(c, r, q, d);
    subf(c, r, r, n);
    if (size == 8) {
        rldimi(c, q, r, 8, 48);
        m.write_guest(0, 16, q);
    } else {
        m.write_guest(0, size, q, false);
        m.write_guest(2, size, r, false);
    }
}

bool maker::muldiv() {
    i->op == op_mul || i->op == op_imul ? multiply(*this, *i) : divide(*this, *i);
    return true;
}

}  // namespace p18
