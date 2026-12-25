// The x87's loads, stores and moves of numbers, but those of decimal numbers, and its control word. What each does is as in
// lift/x87.cpp. A region does not know TOP: a register is found by the status word when the instruction runs.
//
// The region has code for what nearly every one of them meets: no exception waits, a register that is read is full and one
// that is pushed into empty, the number is normal or 0, a result fits and is rounded to nearest or cut, and the exception
// for one that is not exact is masked. Anything else is found before the state changes, and the routine that does the whole
// instruction does it (whole.h). Registers are named by their numbers here, r3 to r8 the temporaries, since the stubs must
// know them.
#include "../routines/x87.h"
#include "maker.h"

namespace p18 {

namespace {

constexpr s64 control_at = __builtin_offsetof(state, x87_control), status_at = __builtin_offsetof(state, x87_status),
              tag_at = __builtin_offsetof(state, x87_tag), numbers_at = __builtin_offsetof(state, x87);
constexpr int bias = 0x3FFF;

struct unit {
    maker &m;
    code &c;
    const insn &i;
    const operand &o;

    explicit unit(maker &m) : m(m), c(m.c), i(*m.i), o(i.operands[0]) {}

    void rarely(u32 bit, bool when) { m.seldom(stub::seldom, bit, when); }

    // r3 = the status word
    void begin() {
        ld(c, 3, status_at, state_register);
        if (!m.calm) {
            andi_(c, 0, 3, x87_es);
            rarely(is_eq, false);
            m.calm = true;
        }
    }
    void physical(u32 to, int n) {                       // the number of the register that is ST(n)
        if (n)
            addi(c, to, 3, 0x800 * n);
        rlwinm(c, to, n ? to : 3, 21, 29, 31);
    }
    void must_be(bool full, u32 number) {
        ld(c, 0, tag_at, state_register);
        srd(c, 0, 0, number);
        andi_(c, 0, 0, 1);
        rarely(is_eq, full);
    }
    void find(u32 to, u32 number) {                      // where the register is in the state block, less numbers_at
        sldi(c, to, number, 4);
        add(c, to, to, state_register);
    }
    void get(u32 significand, u32 se, u32 number) {
        find(se, number);
        ld(c, significand, numbers_at, se);
        ld(c, se, numbers_at + 8, se);
    }
    void put(u32 number, u32 significand, u32 se) {
        find(8, number);
        std(c, significand, numbers_at, 8);
        std(c, se, numbers_at + 8, 8);
    }

    // The end: the tag, where a register is filled or emptied, the status word in r3 with TOP moved by so much and C1 clear, or
    // with the bits of register `more`, and the pointers to the instruction and its operand.
    void finish(u32 filled = 0, u32 emptied = 0, int by = 0, u32 more = 0) {
        if (filled || emptied) {
            ld(c, 8, tag_at, state_register);
            if (filled) {
                li(c, 0, 1);
                sld(c, 0, 0, filled);
                or_(c, 8, 8, 0);
            }
            if (emptied) {
                li(c, 0, 1);
                sld(c, 0, 0, emptied);
                andc(c, 8, 8, 0);
            }
            std(c, 8, tag_at, state_register);
            m.in_mmx = false;
        }
        if (by) {
            addi(c, 0, 3, 0x800 * by);
            rlwimi(c, 3, 0, 0, 18, 20);
        }
        andi_(c, 3, 3, 0xFDFF);                          // C1
        if (more)
            or_(c, 3, 3, more);
        std(c, 3, status_at, state_register);
        constant(c, 0, m.pc);
        std(c, 0, __builtin_offsetof(state, x87_ip), state_register);
        if (i.count && i.operands[i.count - 1].kind == memory) {
            m.temporaries = 0;
            const u32 t = m.temporary();
            std(c, m.sum(i.operands[i.count - 1], t), __builtin_offsetof(state, x87_dp), state_register);
        }
    }

    // memory, with r3 to `to` in use
    void load(u32 bits, u32 to, s64 more = 0) {
        m.temporaries = to - 3;
        m.guest_load(bits, to, m.address_of(o, more));
    }
    void store(u32 bits, u32 from, u32 last, s64 more = 0) {
        m.temporaries = last - 2;
        m.guest_store(bits, from, m.address_of(o, more));
    }

    // r6 = the significand, r7 = sign and exponent, from r5
    void widen(u32 bits) {
        const bool single = bits == 32;
        if (single)
            rlwinm(c, 7, 5, 9, 24, 31);
        else
            rldicl(c, 7, 5, 12, 53);
        addi(c, 7, 7, -1);
        cmplwi(c, 0, 7, single ? 0xFE : 0x7FE);
        m.seldom(stub::loaded_zero, is_lt, false).size = u8(bits);
        const u32 zero = m.nstubs - 1;
        sldi(c, 6, 5, single ? 40 : 11);
        li(c, 0, 1);
        rldimi(c, 6, 0, 63, 0);
        addi(c, 7, 7, bias + 1 - (single ? 127 : 1023));
        srdi(c, 0, 5, bits - 1);
        rldimi(c, 7, 0, 15, 48);
        m.stubs[zero].back = c.at;
    }
    void widen_integer() {
        sradi(c, 0, 5, 63);
        xor_(c, 6, 5, 0);
        subf(c, 6, 0, 6);
        cntlzd(c, 8, 6);
        sld(c, 6, 6, 8);
        subfic(c, 7, 8, bias + 63);
        rldimi(c, 7, 0, 15, 48);
        cmpdi(c, 0, 5, 0);
        isel(c, 7, 0, 7, is_eq);
    }

    void push() {
        begin();
        physical(4, -1);
        must_be(false, 4);
        if (i.op == op_fldz) {
            li(c, 6, 0);
            li(c, 7, 0);
        } else if (i.op == op_fld1) {
            constant(c, 6, u64{1} << 63);
            li(c, 7, bias);
        } else if (o.kind == x87_register) {
            physical(5, o.reg);
            must_be(true, 5);
            get(6, 7, 5);
        } else if (i.op == op_fild) {
            load(o.size, 5);
            if (o.size < 64)
                m.signs(5, o.size, 5);
            widen_integer();
        } else if (o.size == 80) {
            load(64, 6);
            load(16, 7, 8);
        } else {
            load(o.size, 5);
            widen(o.size);
        }
        put(4, 6, 7);
        finish(4, 0, -1);
    }

    void top_in_4_5() {
        begin();
        physical(3, 0);
        must_be(true, 3);
        get(4, 5, 3);
    }
    void after_store(bool pops, u32 more) {              // which is r4 or 0
        if (more)
            mr(c, 4, 3);
        ld(c, 3, status_at, state_register);
        if (pops)
            physical(5, 0);
        finish(0, pops ? 5 : 0, pops, more ? 4 : 0);
    }
    // r3 = C1 when `up` is 1, and the exception when `rest` is not 0
    void not_exact(u32 up, u32 rest) {
        cntlzd(c, 0, rest);
        srdi(c, 0, 0, 6);
        xori(c, 0, 0, 1);
        sldi(c, 3, up, 9);
        rlwimi(c, 3, 0, 5, 26, 26);
    }

    void store_real(bool pops) {
        if (o.kind == x87_register) {
            begin();
            physical(4, 0);
            must_be(true, 4);
            if (o.reg) {
                physical(5, o.reg);
                get(6, 7, 4);
                put(5, 6, 7);
            }
            finish(o.reg ? 5 : 0, pops ? 4 : 0, pops);
            return;
        }
        top_in_4_5();
        if (o.size == 80) {
            store(64, 4, 5);
            store(16, 5, 5, 8);
            after_store(pops, 0);
            return;
        }
        const bool single = o.size == 32;
        const u32 out = single ? 40 : 11;                // bits that are lost
        ld(c, 0, control_at, state_register);
        andi_(c, 0, 0, 0xC00 | x87_pe);
        cmplwi(c, 0, 0, x87_pe);
        rarely(is_eq, false);
        clear_above(c, 6, 4, out);
        srdi(c, 7, 4, out);
        li(c, 8, -1);
        srdi(c, 8, 8, 65 - out);
        clear_above(c, 0, 7, 1);
        add(c, 8, 8, 6);
        add(c, 8, 8, 0);
        srdi(c, 8, 8, out);                              // 1 when it is rounded up: half and the lowest bit that stays go to even
        add(c, 7, 7, 8);
        not_exact(8, 6);
        cmpdi(c, 0, 4, 0);
        m.seldom(stub::stored_zero, is_lt, false).size = o.size;
        const u32 zero = m.nstubs - 1;
        rlwinm(c, 8, 5, 0, 17, 31);
        addi(c, 8, 8, -(bias - (single ? 127 : 1023)) - 1);
        cmplwi(c, 0, 8, single ? 253 : 2045);            // the greatest exponent is left out: it could go over
        rarely(is_lt, false);
        sldi(c, 8, 8, single ? 23 : 52);
        add(c, 4, 7, 8);                                 // the leading 1 adds one to the exponent
        srdi(c, 0, 5, 15);
        single ? rlwimi(c, 4, 0, 31, 0, 0) : rldimi(c, 4, 0, 63, 0);
        m.stubs[zero].back = c.at;
        store(o.size, 4, 4);
        after_store(pops, 3);
    }

    void store_integer(bool truncated, bool pops) {
        top_in_4_5();
        rlwinm(c, 3, 5, 0, 17, 31);
        subfic(c, 3, 3, bias + 63);                      // so many bits are behind the point
        cmpdi(c, 0, 4, 0);
        m.seldom(stub::stored_zero, is_lt, false).size = 0;
        const u32 zero = m.nstubs - 1;
        cmplwi(c, 0, 3, 64);
        m.seldom(stub::small, is_gt, true);
        const u32 small = m.nstubs - 1;
        srd(c, 6, 4, 3);
        subfic(c, 0, 3, 64);
        sld(c, 7, 4, 0);
        m.stubs[small].back = c.at;
        ld(c, 8, control_at, state_register);
        andi_(c, 0, 8, x87_pe);
        rarely(is_eq, true);
        if (truncated) {
            li(c, 8, 0);
        } else {
            rlwinm(c, 3, 8, 22, 30, 31);                 // 0 to nearest, 3 cut
            addi(c, 3, 3, 1);
            andi_(c, 0, 3, 2);
            rarely(is_eq, false);
            li(c, 8, -1);
            srdi(c, 8, 8, 1);
            clear_above(c, 0, 6, 1);
            add(c, 8, 8, 0);
            cmpdi(c, 0, 3, 1);
            isel(c, 8, 0, 8, is_gt);
            addc(c, 0, 7, 8);
            li(c, 0, 0);
            adde(c, 8, 0, 0);
            add(c, 6, 6, 8);
        }
        srdi(c, 0, 6, o.size - 1);                       // the least number of the size goes the other way too
        cmpdi(c, 0, 0, 0);
        rarely(is_eq, false);
        not_exact(8, 7);
        extsh(c, 0, 5);
        sradi(c, 0, 0, 63);
        xor_(c, 4, 6, 0);
        subf(c, 4, 0, 4);
        m.stubs[zero].back = c.at;
        store(o.size, 4, 4);
        after_store(pops, 3);
    }

    void exchange() {
        begin();
        physical(4, 0);
        must_be(true, 4);
        if (o.reg) {
            physical(5, o.reg);
            must_be(true, 5);
            find(4, 4);
            find(5, 5);
            ld(c, 6, numbers_at, 4);
            ld(c, 7, numbers_at + 8, 4);
            ld(c, 8, numbers_at, 5);
            ld(c, 0, numbers_at + 8, 5);
            std(c, 8, numbers_at, 4);
            std(c, 0, numbers_at + 8, 4);
            std(c, 6, numbers_at, 5);
            std(c, 7, numbers_at + 8, 5);
        }
        finish();
    }

    void sign() {
        begin();
        physical(4, 0);
        must_be(true, 4);
        find(4, 4);
        ld(c, 5, numbers_at + 8, 4);
        i.op == op_fchs ? xori(c, 5, 5, 0x8000) : rlwinm(c, 5, 5, 0, 17, 31);
        std(c, 5, numbers_at + 8, 4);
        finish();
    }

    void load_control() {
        begin();
        load(16, 4);
        andi_(c, 4, 4, 0x1F3F);
        ori(c, 4, 4, 0x40);
        andc(c, 0, 3, 4);
        andi_(c, 0, 0, 0x3F);                            // an exception that is no longer masked
        rarely(is_eq, false);
        std(c, 4, control_at, state_register);
    }

    bool make() {
        switch (i.op) {
        case op_fld:
        case op_fild:
        case op_fldz:
        case op_fld1: push(); return true;
        case op_fst: store_real(false); return true;
        case op_fstp: store_real(true); return true;
        case op_fist: store_integer(false, false); return true;
        case op_fistp: store_integer(false, true); return true;
        case op_fisttp: store_integer(true, true); return true;
        case op_fxch: exchange(); return true;
        case op_fchs:
        case op_fabs: sign(); return true;
        case op_fldcw: load_control(); return true;
        case op_fnstcw:
        case op_fnstsw: {
            const u32 r = m.temporary();
            ld(c, r, i.op == op_fnstcw ? control_at : status_at, state_register);
            m.write(o, r);
            return true;
        }
        default: return false;
        }
    }
};

}  // namespace

bool maker::x87() { return unit(*this).make() || by_routine(); }

// A number the region's code was not made for; true, by the condition that is given, when it is one that the region can go
// on with after all.
u32 maker::x87_goes_on(const stub &s) {
    switch (s.what) {
    case stub::loaded_zero:                              // r6 and r7 from r5
        sldi(c, 0, 5, 65 - s.size);
        cmpdi(c, 0, 0, 0);
        li(c, 6, 0);
        srdi(c, 7, 5, s.size - 1);
        sldi(c, 7, 7, 15);
        return is_eq;
    case stub::stored_zero:                              // r3 and r4 from r4 and r5; without a size an integer
        rlwinm(c, 0, 5, 0, 17, 31);
        or_(c, 0, 0, 4);
        cmpdi(c, 0, 0, 0);
        li(c, 3, 0);
        li(c, 4, 0);
        if (s.size) {
            srdi(c, 4, 5, 15);
            sldi(c, 4, 4, s.size - 1);
        }
        return is_eq;
    default:                                             // less than a half: r6 and r7
        cmpdi(c, 0, 3, 0);
        li(c, 6, 0);
        li(c, 7, 1);
        return is_gt;
    }
}

}  // namespace p18
