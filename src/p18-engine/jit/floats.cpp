// The floating point of SSE, SSE2 and SSE3 on XMM registers, its conversions included. Page numbers are those of the PDF of
// Intel's combined manual, 325462; "ISA" is the Power ISA 2.07B, by the pages of its PDF. The results are those of
// lift/sse_fp.cpp and lift/sse_cvt.cpp.
//
// An operation is one of POWER8's as long as MXCSR is in its ordinary mode (routines/sse_fp.h) and the numbers are ones on
// which both processors agree. The first is looked at once in a region. The second is asked of POWER8's test for software
// division, which looks at a whole register at once: against 1.0 it finds NaN, infinity, a denormal number and the smallest
// normal ones (ISA p. 509, 608). What it has found right is kept in `fine`, so that in a row of operations only new numbers
// are tested. A number that fails sends the instruction to the routine that does it whole (whole.h), and the guest goes on
// after it in a region of its own, so that nothing known on the straight way is lost. An operation tried in vain does no
// harm: it raises nothing x86 would not.
//
// Registers: vector register n is VSX's 32 + n. VSX's 0 and 1 hold 1.0 in all lanes once it is needed, 2 to 8 are for the
// instruction, 9 to 13 for its stub.
#include "../routines/sse_fp.h"
#include "maker.h"

namespace p18 {

namespace x = vsx;

enum : u32 { general_protection_fault = 13, first_copy = 4, first_free = 2, last_free = 8 };

// Bits of maker::fine.
enum : u32 { fine_double = 1, fine_doubles = 3, fine_single = 4, fine_singles = 0x3C };
constexpr u32 fine_of(bool wide, bool scalar) {
    return wide ? (scalar ? fine_double : fine_doubles) : scalar ? fine_single : fine_singles;
}

// Whether a sse3 instruction is one of floats.cpp.
bool of_pairs(u32 op) {
    return op == op_addsubps || op == op_addsubpd || op == op_haddps || op == op_haddpd || op == op_hsubps || op == op_hsubpd;
}

namespace {

// Three bits of a field of the condition register: 1, one that is not used, and whether a number fails.
constexpr u32 failed(u32 field) { return 4 * field + 2; }
using vsx_form = void (*)(code &, u32, u32, u32);

void test_division(code &c, u32 field, u32 a, u32 b, bool wide, bool scalar) {
    wide ? (scalar ? x::xstdivdp : x::xvtdivdp)(c, field, a, b) : x::xvtdivsp(c, field, a, b);
}

struct floats {
    maker &m;
    code &c;
    const insn &i;
    const operand &to, &from;
    u32 next_free = first_free;
    u32 tests = 0;                                       // fields of the condition register in use: 7, 6, 5

    struct lanes {
        u32 v;
        bool fine;
    };

    explicit floats(maker &m) : m(m), c(m.c), i(*m.i), to(i.operands[0]), from(i.operands[1]) {}

    // ---- numbers

    u32 fresh() {
        if (next_free > last_free) {
            m.wrong = true;
            return last_free;
        }
        return next_free++;
    }
    u32 one(bool wide) {
        const u32 v = wide ? 0 : 1;
        if (!m.one_known[v]) {
            const u32 t = m.vector();
            vspltisw(c, t, 1);
            wide ? x::xvcvsxwdp(c, v, 32 + t) : x::xvcvsxwsp(c, v, 32 + t);
            m.one_known[v] = true;
        }
        return v;
    }
    u32 on_the_left(u32 general) {
        const u32 v = fresh();
        x::mtvsrd(c, v, general);
        return v;
    }
    u32 in_both(u64 number) {                            // in both halves
        constant(c, 0, number);
        const u32 v = on_the_left(0);
        x::xxpermdi(c, v, v, v, 0);
        return v;
    }
    // An operand: a scalar double on the left, a scalar single in all four lanes.
    lanes get(const operand &o, bool wide, bool scalar) {
        const u32 all = fine_of(wide, scalar);
        lanes r{0, false};
        if (o.kind == xmm_register) {
            r = {32 + m.xmm(o.reg), (m.fine[o.reg] & all) == all};
        } else if (scalar) {
            r.v = on_the_left(m.read_register(o));
        } else {
            const u32 v = m.vector();
            m.guest_load_vector(v, m.aligned(o));
            r.v = 32 + v;
        }
        if (scalar && !wide) {
            const u32 v = fresh();
            x::xxspltw(c, v, r.v, 1);
            r.v = v;
        }
        return r;
    }
    // The first two singles, the first one in words 0 and 1, the second in 2 and 3.
    lanes two_singles() {
        const bool is_register = from.kind == xmm_register;
        const u32 y = is_register ? 32 + m.xmm(from.reg) : on_the_left(m.read_register(from)), v = fresh();
        x::xxmrghw(c, v, y, y);
        x::xxpermdi(c, v, v, v, 2);
        return {v, is_register && (m.fine[from.reg] & 12) == 12};
    }

    // ---- results; `known` is what is fine of them

    u32 target() {
        m.vectors_taken |= 1u << (first_copy + to.reg);
        return 32 + first_copy + to.reg;
    }
    bool put(u32 v, bool wide, bool scalar, u32 known) {
        u32 kept = 0;
        const u32 d = target();
        if (scalar) {
            m.xmm(to.reg);
            kept = m.fine[to.reg] & (wide ? fine_doubles - fine_double + 0x30 : fine_doubles - fine_double + fine_singles - fine_single);
            if (!wide) {
                const u32 t = fresh();
                x::xxmrghw(c, t, d, v);
                v = t;
            }
            x::xxpermdi(c, d, v, d, 1);
        } else if (v != d) {
            x::xxlor(c, d, v, v);
        }
        m.set_xmm(to.reg, d - 32);
        m.fine[to.reg] = u8(kept | known);
        return true;
    }
    // Two results from words 0 and 2 to the lower half, zeros above it.
    bool put_two(u32 v) {
        const u32 t = fresh(), z = fresh();
        x::xxpermdi(c, t, v, v, 2);
        x::xxmrghw(c, t, t, v);
        x::xxlxor(c, z, z, z);
        x::xxpermdi(c, target(), t, z, 0);
        return put(target(), true, false, fine_doubles - fine_double + 0x30);
    }

    // ---- tests, and what comes when one fails: before anything of the guest is written

    void test(u32 a, u32 by, bool wide, bool scalar) { test_division(c, 7 - tests++, a, by, wide, scalar); }
    void check(lanes a, bool wide, bool scalar) {
        if (!a.fine)
            test(a.v, one(wide), wide, scalar);
    }
    void check(lanes a, lanes b, bool wide, bool scalar) {
        if (a.fine || b.fine || a.v == b.v || !scalar) {
            check(a, wide, scalar);
            if (a.v != b.v)
                check(b, wide, scalar);
            return;
        }
        const u32 t = fresh();                           // two scalars in one register
        wide ? x::xxpermdi(c, t, a.v, b.v, 0) : x::xxmrghw(c, t, a.v, b.v);
        test(t, one(wide), wide, false);
    }
    stub *decide(enum stub::kind what = stub::seldom) {
        if (!tests)
            return nullptr;
        for (u32 n = 1; n < tests; n++)
            cror(c, failed(7), failed(7), failed(7 - n));
        tests = 0;
        return &m.seldom(what, failed(7), true);
    }

    // ---- operations

    bool arithmetic(sse_operation what, bool wide, bool scalar) {
        static constexpr vsx_form forms[4][3] = {{x::xvaddsp, x::xvadddp, x::xsadddp}, {x::xvsubsp, x::xvsubdp, x::xssubdp},
                                                 {x::xvmulsp, x::xvmuldp, x::xsmuldp}, {x::xvdivsp, x::xvdivdp, x::xsdivdp}};
        const vsx_form f = forms[what][wide + (wide && scalar)];
        const lanes b = get(from, wide, scalar), a = get(to, wide, scalar);
        m.ordinary_mode();
        if (what == sse_mul) {
            const u32 r = fresh();
            f(c, r, a.v, b.v);
            check(a, b, wide, scalar);
            test(r, r, wide, scalar);                    // fails for zero, too; what that is of is seen in the stub
            stub &s = *decide(stub::product);
            s.to = u8(r);
            s.at = u8(a.v);
            s.value = u8(b.v);
            s.size = u8(wide | scalar << 1);
            return put(r, wide, scalar, fine_of(wide, scalar));
        }
        if (what == sse_div)
            test(a.v, b.v, wide, scalar);                // that the quotient is a normal number, too
        else
            check(a, b, wide, scalar);                   // the smallest fine numbers still have normal sums
        decide();
        const u32 r = scalar ? fresh() : target();
        f(c, r, a.v, b.v);
        return put(r, wide, scalar, 0);
    }
    bool root(bool wide, bool scalar) {
        const lanes b = get(from, wide, scalar);
        m.ordinary_mode();
        wide ? (scalar ? x::xstsqrtdp : x::xvtsqrtdp)(c, 7, b.v) : x::xvtsqrtsp(c, 7, b.v);
        tests++;
        stub &s = *decide(stub::root);                   // that of zero is right as well
        s.value = u8(b.v);
        s.size = u8(wide | scalar << 1);
        const u32 r = scalar ? fresh() : target();
        wide ? (scalar ? x::xssqrtdp : x::xvsqrtdp)(c, r, b.v) : x::xvsqrtsp(c, r, b.v);
        return put(r, wide, scalar, fine_of(wide, scalar));
    }
    // For the comparisons, which have no scalar form: the first lanes of both in a register each, whose other lanes are the
    // same two numbers.
    void pair(lanes &a, lanes &b, bool wide, bool scalar) {
        if (wide && scalar) {
            const u32 t = fresh(), u = fresh();
            x::xxpermdi(c, t, a.v, b.v, 0);
            x::xxpermdi(c, u, t, t, 2);
            a.v = t;
            b.v = u;
            if (!(a.fine && b.fine))
                test(t, one(true), true, false);
        } else {
            check(a, b, wide, scalar);
        }
        decide();
    }
    bool chosen(bool most, bool wide, bool scalar) {     // the second operand when they are equal, p. 1301
        lanes b = get(from, wide, scalar), a = get(to, wide, scalar);
        m.ordinary_mode();
        pair(a, b, wide, scalar);
        const u32 by = fresh(), r = scalar ? fresh() : target();
        (wide ? x::xvcmpgtdp : x::xvcmpgtsp)(c, by, most ? a.v : b.v, most ? b.v : a.v);
        x::xxsel(c, r, b.v, a.v, by);
        return put(r, wide, scalar, fine_of(wide, scalar));
    }
    bool compare(bool wide, bool scalar) {
        const u32 which = u32(i.operands[2].value) & 7;
        lanes b = get(from, wide, scalar), a = get(to, wide, scalar);
        m.ordinary_mode();
        pair(a, b, wide, scalar);
        const u32 r = scalar ? fresh() : target();
        switch (which & 3) {
        case 0: (wide ? x::xvcmpeqdp : x::xvcmpeqsp)(c, r, a.v, b.v); break;
        case 1: (wide ? x::xvcmpgtdp : x::xvcmpgtsp)(c, r, b.v, a.v); break;
        case 2: (wide ? x::xvcmpgedp : x::xvcmpgesp)(c, r, b.v, a.v); break;
        case 3: x::xxlxor(c, r, r, r); break;            // no NaN is here
        }
        if (which & 4)
            x::xxlnor(c, r, r, r);
        return put(r, wide, scalar, 0);
    }
    // comis, ucomis: ZF when equal, CF when less, the others 0, p. 844; they differ in what a NaN raises.
    bool ordered(bool wide) {
        lanes b = get(from, wide, true), a = get(to, wide, true);
        m.ordinary_mode();
        check(a, b, wide, true);
        decide();
        m.replace();
        if (!m.live_after)
            return true;
        if (!wide) {
            const u32 t = fresh(), u = fresh();
            x::xscvspdpn(c, t, a.v);
            x::xscvspdpn(c, u, b.v);
            a.v = t;
            b.v = u;
        }
        x::xscmpudp(c, 6, a.v, b.v);
        const u32 word = m.slot(), t = m.temporary();
        mfocrf_6(c, t);                                  // less, greater, equal, unordered: the bits 7 to 4
        m.move_bit(word, t, 5, at_zf);
        m.insert_bit(word, t, 7, at_cf);
        m.set_word(word);
        return true;
    }
    // rcp, rsqrt: within 1.5 * 2^-12, p. 1827, 1883; vrefp and vrsqrtefp are within 2^-12, ISA p. 334, and leave FPSCR alone.
    // They do not look at MXCSR.
    bool estimate(bool of_root, bool scalar) {
        const lanes b = get(from, false, scalar);
        if (of_root) {
            x::xvtsqrtsp(c, 7, b.v);
            tests++;
        } else {
            test(one(false), b.v, false, false);
        }
        decide();
        const u32 y = m.vector(), r = scalar ? m.vector() : target() - 32;
        if (b.v < 32)
            x::xxlor(c, 32 + y, b.v, b.v);
        (of_root ? vrsqrtefp : vrefp)(c, r, b.v < 32 ? y : b.v - 32);
        return put(32 + r, false, scalar, of_root ? fine_of(false, scalar) : 0);
    }
    bool pairs(bool wide, bool subtract) {               // hadd, hsub: of the destination's pairs, then of the source's
        const lanes b = get(from, wide, false), a = get(to, wide, false);
        m.ordinary_mode();
        check(a, b, wide, false);
        decide();
        const u32 first = fresh(), second = fresh();
        if (wide) {
            x::xxpermdi(c, first, a.v, b.v, 0);
            x::xxpermdi(c, second, a.v, b.v, 3);
        } else {
            const u32 low = fresh(), high = fresh();
            x::xxmrghw(c, low, a.v, b.v);
            x::xxmrglw(c, high, a.v, b.v);
            x::xxmrglw(c, first, high, low);
            x::xxmrghw(c, second, high, low);
        }
        (wide ? (subtract ? x::xvsubdp : x::xvadddp) : subtract ? x::xvsubsp : x::xvaddsp)(c, target(), first, second);
        return put(target(), wide, false, 0);
    }
    bool add_and_subtract(bool wide) {                   // subtracts in the lanes of even number: adds what has the other sign
        const lanes b = get(from, wide, false), a = get(to, wide, false);
        m.ordinary_mode();
        check(a, b, wide, false);
        decide();
        const u32 t = fresh();
        constant(c, 0, wide ? u64{1} << 63 : 0x80000000);
        x::mtvsrd(c, t, 0);
        if (wide) {
            const u32 z = fresh();
            x::xxlxor(c, z, z, z);
            x::xxpermdi(c, t, t, z, 0);
        } else {
            x::xxpermdi(c, t, t, t, 0);
        }
        x::xxlxor(c, t, t, b.v);
        (wide ? x::xvadddp : x::xvaddsp)(c, target(), a.v, t);
        return put(target(), wide, false, 0);
    }

    // ---- conversions

    u32 integer() {                                      // of 32 or 64 bits, on the left with its sign above it
        return on_the_left(m.signs(m.read_register(from), from.size));
    }
    bool from_integer(bool wide) {                       // cvtsi2sd, cvtsi2ss
        const u32 b = integer(), r = fresh();
        if (!wide || from.size == 64)                    // 32 bits are exact in a double
            m.ordinary_mode();
        if (wide) {
            x::xscvsxddp(c, r, b);
        } else {                                         // xscvsxdsp rounds to a double first, ISA p. 453; this once, p. 186
            x::fcfids(c, r, b);
            x::xscvdpspn(c, r, r);
        }
        return put(r, wide, true, fine_of(wide, true));
    }
    bool from_integers(bool wide) {                      // cvtdq2pd, cvtdq2ps
        const lanes b = wide ? two_singles() : get(from, false, false);
        if (!wide)
            m.ordinary_mode();
        (wide ? x::xvcvsxwdp : x::xvcvsxwsp)(c, target(), b.v);
        return put(target(), wide, false, fine_of(wide, false));
    }
    bool widened(bool scalar) {                          // exact, if not of a denormal number or a NaN
        const lanes b = scalar ? get(from, false, true) : two_singles();
        check(b, false, scalar);
        decide();
        const u32 r = scalar ? fresh() : target();
        (scalar ? x::xscvspdpn : x::xvcvspdp)(c, r, b.v);
        return put(r, true, scalar, fine_of(true, scalar));
    }
    // A test against 2^(e - 1023) fails from 2^e on, against 2^(n + 1021) below 2^n, for normal numbers and NaN: ISA p. 509.
    static constexpr u64 power(int e) { return u64(e + 1023) << 52; }
    bool narrowed(bool scalar) {
        const lanes b = get(from, true, scalar);
        m.ordinary_mode();
        test(b.v, in_both(power(-127 + 1021)), true, scalar);  // from -126 on a single is normal
        decide();
        const u32 r = fresh();
        (scalar ? x::xscvdpsp : x::xvcvdpsp)(c, r, b.v);
        return scalar ? put(r, false, true, 0) : put_two(r);
    }
    bool to_integer(bool wide, bool truncate) {          // to a general register
        const lanes b = get(from, wide, true);
        u32 v = b.v;
        m.ordinary_mode();
        if (!wide) {
            v = fresh();
            x::xscvspdpn(c, v, b.v);
        }
        // to 32 bits a number of 30 is still one of them however it is rounded
        test(v, in_both(power((to.size == 64 ? 63 : truncate ? 31 : 30) - 1023)), true, true);
        decide();
        const u32 r = fresh(), t = m.temporary();
        if (!truncate) {
            x::xsrdpic(c, r, v);
            v = r;
        }
        x::xscvdpsxds(c, r, v);
        x::mfvsrd(c, t, r);
        m.write(to, t);
        return true;
    }
    bool to_integers(bool wide, bool truncate) {         // to four, or of two doubles to two with zeros above
        const lanes b = get(from, wide, false);
        u32 v = b.v;
        m.ordinary_mode();
        const u64 single = u64{31} << 23;                // 2^(31 - 127)
        test(v, in_both(wide ? power((truncate ? 31 : 30) - 1023) : single << 32 | single), wide, false);
        decide();
        const u32 r = fresh();
        if (!truncate) {
            (wide ? x::xvrdpic : x::xvrspic)(c, r, v);
            v = r;
        }
        (wide ? x::xvcvdpsxws : x::xvcvspsxws)(c, r, v);
        return wide ? put_two(r) : put(r, false, false, 0);
    }

    bool make();
};

bool floats::make() {
    switch (i.op) {
#define FORMS(name, what, ...) \
    case op_##name##ps: return what(__VA_ARGS__ false, false); \
    case op_##name##pd: return what(__VA_ARGS__ true, false); \
    case op_##name##ss: return what(__VA_ARGS__ false, true); \
    case op_##name##sd: return what(__VA_ARGS__ true, true);
#define WITH(...) __VA_ARGS__,
    FORMS(add, arithmetic, WITH(sse_add))
    FORMS(sub, arithmetic, WITH(sse_sub))
    FORMS(mul, arithmetic, WITH(sse_mul))
    FORMS(div, arithmetic, WITH(sse_div))
    FORMS(sqrt, root, )
    FORMS(min, chosen, WITH(false))
    FORMS(max, chosen, WITH(true))
    FORMS(cmp, compare, )
#undef WITH
#undef FORMS
    case op_ucomiss: case op_comiss: return ordered(false);
    case op_ucomisd: case op_comisd: return ordered(true);
    case op_rcpps: return estimate(false, false);
    case op_rcpss: return estimate(false, true);
    case op_rsqrtps: return estimate(true, false);
    case op_rsqrtss: return estimate(true, true);
    case op_haddps: return pairs(false, false);
    case op_haddpd: return pairs(true, false);
    case op_hsubps: return pairs(false, true);
    case op_hsubpd: return pairs(true, true);
    case op_addsubps: return add_and_subtract(false);
    case op_addsubpd: return add_and_subtract(true);
    case op_cvtsi2ss: return from_integer(false);
    case op_cvtsi2sd: return from_integer(true);
    case op_cvtdq2ps: return from_integers(false);
    case op_cvtdq2pd: return from_integers(true);
    case op_cvtss2sd: return widened(true);
    case op_cvtps2pd: return widened(false);
    case op_cvtsd2ss: return narrowed(true);
    case op_cvtpd2ps: return narrowed(false);
    case op_cvtss2si: return to_integer(false, false);
    case op_cvttss2si: return to_integer(false, true);
    case op_cvtsd2si: return to_integer(true, false);
    case op_cvttsd2si: return to_integer(true, true);
    case op_cvtps2dq: return to_integers(false, false);
    case op_cvttps2dq: return to_integers(false, true);
    case op_cvtpd2dq: return to_integers(true, false);
    case op_cvttpd2dq: return to_integers(true, true);
    default: return false;
    }
}

}  // namespace

void maker::ordinary_mode() {
    if (usual)
        return;
    ld(c, 0, s64(__builtin_offsetof(state, mxcsr)), state_register);
    xori(c, 0, 0, u32(mxcsr_ordinary));
    andi_(c, 0, 0, u32(mxcsr_mode));
    seldom(stub::seldom, is_eq, false);
    usual = true;
}

bool maker::floating_point() {
    if (!j.usual || i->op == op_ldmxcsr || i->op == op_stmxcsr)
        return by_routine();
    return floats(*this).make();
}

// A second look where a number failed that may be zero: gives the bit that says that it is not only that.
u32 maker::zeros_allowed(const stub &s) {
    enum : u32 { t = 9, z = 10, zero = 11, ones = 12, both = 13 };
    const bool wide = s.size & 1, scalar = s.size & 2, product = s.what == stub::product;
    constant(c, 0, wide ? u64{0x3FF} << 52 : 0x3F8000003F800000);
    x::mtvsrd(c, ones, 0);
    x::xxpermdi(c, ones, ones, ones, 0);
    x::xxlxor(c, zero, zero, zero);
    const vsx_form equal = wide ? x::xvcmpeqdp : x::xvcmpeqsp;
    u32 y = s.value;
    if (scalar && wide) {                                // both operands, without what is beside them
        x::xxpermdi(c, both, product ? s.at : y, y, 0);
        y = both;
    }
    equal(c, z, y, zero);
    if (!product) {
        x::xxsel(c, t, y, ones, z);
        wide ? x::xvtsqrtdp(c, 7, t) : x::xvtsqrtsp(c, 7, t);
        return failed(7);
    }
    test_division(c, 7, y, ones, wide, false);
    if (scalar && wide) {
        x::xxpermdi(c, t, z, z, 2);
    } else {
        test_division(c, 6, s.at, ones, wide, false);
        cror(c, failed(7), failed(7), failed(6));
        equal(c, t, s.at, zero);
    }
    x::xxlor(c, z, z, t);
    x::xxsel(c, t, s.to, ones, z);
    test_division(c, 5, t, t, wide, scalar);
    cror(c, failed(7), failed(7), failed(5));
    return failed(7);
}

}  // namespace p18
