// The x87's instructions as whole ones (whole.h). What each does with the stack and the status word is as in lift/x87.cpp and
// lift/x87_trans.cpp; page numbers are those of the PDF of Intel's combined manual, 325462.
//
// An instruction that waits raises #MF first when an exception is pending. All that can fault comes before the state changes:
// memory, then registers, tags and status, then the pointers to the last instruction and its operand.
#include "../routines/routine.h"
#include "../routines/x87.h"
#include "whole.h"

namespace p18 {

using u128 = unsigned __int128;

extern "C" {
u128 p18_x87_moved(u64 s, u64 se, u64 words);
u128 p18_x87_from_single(u64 v);
u128 p18_x87_from_double(u64 v);
u128 p18_x87_from_integer(u64 v);
u128 p18_x87_loaded(u64 s, u64 se, u64 words);
u128 p18_x87_add(u64 sa, u64 ea, u64 sb, u64 eb, u64 minus, u64 words);
u128 p18_x87_multiply(u64 sa, u64 ea, u64 sb, u64 eb, u64 words);
u128 p18_x87_divide(u64 sa, u64 ea, u64 sb, u64 eb, u64 words);
u128 p18_x87_root(u64 s, u64 se, u64 words);
u128 p18_x87_remainder(u64 sa, u64 ea, u64 sb, u64 eb, u64 nearest, u64 words);
u128 p18_x87_to_integral(u64 s, u64 se, u64 words);
u128 p18_x87_scale(u64 sa, u64 ea, u64 sb, u64 eb, u64 words);
u128 p18_x87_extract(u64 s, u64 se, u64 which, u64 words);
u64 p18_x87_compare(u64 sa, u64 ea, u64 sb, u64 eb, u64 words);
u64 p18_x87_examine(u64 s, u64 se, u64 empty);
u128 p18_x87_narrowed(u64 s, u64 se, u64 size, u64 words);
u128 p18_x87_to_integer(u64 s, u64 se, u64 size, u64 words);
u128 p18_x87_to_decimal(u64 s, u64 se, u64 words);
u128 p18_x87_from_decimal(u64 lower, u64 upper);
void p18_x87_save(state *s, u64 at, u64 all, u64 half);
void p18_x87_restore(state *s, u64 at, u64 all, u64 half);
u128 p18_x87_sine(u64 s, u64 se, u64 which, u64 words);
u128 p18_x87_tangent(u64 s, u64 se, u64 words);
u128 p18_x87_power(u64 s, u64 se, u64 words);
u128 p18_x87_logarithm(u64 s, u64 se, u64 sy, u64 ey, u64 plus_one, u64 words);
u128 p18_x87_arctangent(u64 s, u64 se, u64 sy, u64 ey, u64 words);
u64 p18_flags(u64 kind, u64 result, u64 operand, u64 bits);
}

namespace {

struct given {
    u64 lower, upper;
    given(u128 v) : lower(u64(v)), upper(u64(v >> 64)) {}
    given(u64 significand, u64 upper) : lower(significand), upper(upper) {}
    x87_value value() const { return {lower, upper & 0xFFFF}; }
    u64 status() const { return upper >> out_status & 0xFFFF; }
    bool nothing() const { return upper >> out_nothing & 1; }
};

struct source {
    x87_value value;
    u64 denormal;            // for the words
};

enum operation { add, multiply, subtract, divide };

struct unit {
    state &s;
    const whole_instruction &w;
    const insn &i;
    const operand &o;

    // ---- registers: n is that of ST(n), -1 the one a push takes

    u32 physical(int n) const { return u32(s.x87_status >> 11) + u32(n) & 7; }
    const x87_value &st(int n) const { return s.x87[physical(n)]; }
    bool full(int n) const { return s.x87_tag >> physical(n) & 1; }
    bool empty(int n) const { return !full(n); }
    void put(int n, x87_value v) const {
        s.x87[physical(n)] = v;
        s.x87_tag |= 1u << physical(n);
    }
    void clear(int n) const { s.x87_tag &= ~(u64{1} << physical(n)); }
    void set_status(u64 v, int by = 0) const {           // with TOP moved by so much
        s.x87_status = by ? (v & 0xFFFF & ~u64{0x3800}) | physical(by) << 11 : v;
    }
    void finish(u64 status, int pops) const {
        for (int k = 0; k < pops; k++)
            clear(k);
        set_status(status, pops);
    }
    u64 words(bool underflow, bool overflow = false, u64 more = 0) const {
        return s.x87_control | s.x87_status << in_status | u64{underflow} << in_underflow | u64{overflow} << in_overflow | more;
    }

    // ---- the end

    void pointers() const {
        s.x87_ip = s.rip;
        if (i.count && i.operands[i.count - 1].kind == memory)
            s.x87_dp = whole::offset(s, w, i.operands[i.count - 1]);
    }
    template <class F> void end(const given &g, F store_) const {
        const u64 status = g.status();
        // the offset first: no instruction that has one changes a general register
        if (g.nothing())
            set_status(status);
        else
            store_(status);
        pointers();
        if (status & x87_es)
            s.x87_opcode = w.x87_opcode;
    }
    void push(const given &g) const {
        end(g, [&](u64 status) {
            put(-1, g.value());
            set_status(status, -1);
        });
    }
    void replace(int n, const given &g, bool pops = false) const {
        end(g, [&](u64 status) {
            put(n, g.value());
            finish(status, pops);
        });
    }

    // ---- operands and operations

    u64 at() const { return whole::address(s, w, o); }
    source from_memory(bool integer) const {
        const u64 from = at();
        if (o.size == 80) {
            const u64 significand = load<u64>(from);
            return {{significand, load<u16>(from + 8)}, 0};
        }
        const u64 v = o.size == 16 ? load<u16>(from) : o.size == 32 ? load<u32>(from) : load<u64>(from);
        if (integer)
            return {given(p18_x87_from_integer(o.size == 16 ? u64(s64(short(v))) : o.size == 32 ? u64(s64(int(v))) : v)).value(), 0};
        const given g = o.size == 32 ? p18_x87_from_single(v) : p18_x87_from_double(v);
        return {g.value(), (g.upper >> 16 & 1) << in_denormal};
    }

    void arithmetic(operation kind, bool reversed, bool integer, bool pops) const {
        int to = 0;
        source from{{0, 0}, 0};
        bool nothing;
        if (o.kind == memory) {
            from = from_memory(integer);
            nothing = empty(0);
        } else {
            to = o.reg;
            const int other = i.operands[1].reg;
            from.value = st(other);
            nothing = empty(to) || empty(other);
        }
        const u64 word = words(nothing, false, from.denormal);
        x87_value a = st(to), b = from.value;
        if (reversed) {
            const x87_value t = a;
            a = b;
            b = t;
        }
        replace(to, kind == multiply ? p18_x87_multiply(a.significand, a.sign_exponent, b.significand, b.sign_exponent, word)
                    : kind == divide ? p18_x87_divide(a.significand, a.sign_exponent, b.significand, b.sign_exponent, word)
                    : p18_x87_add(a.significand, a.sign_exponent, b.significand, b.sign_exponent, kind == subtract ? 0x8000 : 0, word),
                pops);
    }

    void compare(bool integer, bool quiet, bool to_flags, int pops) const {
        source from{{0, 0}, 0};
        bool nothing = empty(0);
        if (i.count && o.kind == memory) {
            from = from_memory(integer);
        } else if (i.op != op_ftst) {
            const int other = i.count ? i.operands[i.count - 1].reg : 1;
            from.value = st(other);
            nothing |= empty(other);
        }
        const u64 word = words(nothing, false, from.denormal | u64{quiet} << in_quiet | u64{to_flags} << in_keep_c1);
        const x87_value a = st(0);
        const u64 upper = p18_x87_compare(a.significand, a.sign_exponent, from.value.significand, from.value.sign_exponent, word);
        end(given(0, upper), [&](u64 status) {
            const u64 relation = upper >> out_relation;
            if (to_flags)
                whole::set_flags(s, relation & six_flags);        // the others are 0, p. 1037
            else
                status = (status & 0xFFFF & ~u64(x87_c0 | x87_c2 | x87_c3)) | relation << 8;
            finish(status, pops);
        });
    }

    void store_real(bool pops) const {
        const x87_value v = st(0);
        const u64 word = words(empty(0));
        const given g = o.kind == x87_register || o.size == 80 ? p18_x87_moved(v.significand, v.sign_exponent, word)
                                                               : p18_x87_narrowed(v.significand, v.sign_exponent, o.size, word);
        end(g, [&](u64 status) {
            if (o.kind == x87_register) {
                put(o.reg, g.value());
            } else if (o.size == 32) {
                store<u32>(at(), u32(g.lower));
            } else {
                store<u64>(at(), g.lower);
                if (o.size == 80)
                    store<u16>(at() + 8, u16(g.upper));
            }
            finish(status, pops);
        });
    }
    void store_integer(bool truncated, bool pops) const {
        const x87_value v = st(0);
        const given g = p18_x87_to_integer(v.significand, v.sign_exponent, o.size, words(empty(0), false, truncated ? 0xC00 : 0));
        end(g, [&](u64 status) {
            o.size == 16 ? store<u16>(at(), u16(g.lower)) : o.size == 32 ? store<u32>(at(), u32(g.lower)) : store<u64>(at(), g.lower);
            finish(status, pops);
        });
    }
    void store_decimal() const {
        const x87_value v = st(0);
        const given g = p18_x87_to_decimal(v.significand, v.sign_exponent, words(empty(0)));
        end(g, [&](u64 status) {
            store<u64>(at(), g.lower);
            store<u16>(at() + 8, u16(g.upper));
            finish(status, 1);
        });
    }

    // log2 10 and the others in 64 bits, to nearest; `down`, `up`: what another rounding adds in the last place, p. 1058. Down and
    // to zero are the settings with bit 10.
    void load_constant(u64 se, u64 significand, bool down = false, bool up = false) const {
        significand -= down ? s.x87_control >> 10 & 1 : 0;
        significand += up && (s.x87_control & 0xC00) == 0x800;
        push(p18_x87_moved(significand, se, words(false, full(-1))));
    }

    void move_if(u32 condition) const {                  // fcmovcc: the source may not be empty, moved or not, p. 234
        const u64 flags = p18_flags(s.flag_kind, s.flag_result, s.flag_operand, s.flag_bits);
        const u64 looked_at[] = {1u << at_cf, 1u << at_zf, 1u << at_cf | 1u << at_zf, 1u << at_pf};
        const bool when = ((flags & looked_at[condition >> 1]) != 0) != (condition & 1);
        const int from = i.operands[i.count - 1].reg;
        const x87_value v = when ? st(from) : st(0);
        const bool nothing = empty(from);
        const given g = p18_x87_moved(v.significand, v.sign_exponent, words(nothing, false, u64{1} << in_keep_c1));
        end(g, [&](u64 status) {
            const u64 tag = s.x87_tag;
            put(0, g.value());
            if (!when && !nothing)
                s.x87_tag = tag;
            set_status(status);
        });
    }

    void exchange() const {
        const int other = o.reg;
        const x87_value a = st(0), b = st(other);
        const given x = p18_x87_moved(a.significand, a.sign_exponent, words(empty(0)));
        const given y = p18_x87_moved(b.significand, b.sign_exponent, words(empty(other)));
        end(p18_x87_moved(0, 0, words(empty(0) || empty(other))), [&](u64 status) {
            put(0, y.value());
            put(other, x.value());
            set_status(status);
        });
    }

    // fsincos, fptan: the result to ST(0), then a push; nothing when the angle is out of range, p. 1074
    void replace_and_push(const given &g, x87_value second) const {
        end(g, [&](u64 status) {
            if (status & x87_c2) {
                set_status(status);
                return;
            }
            put(0, g.value());
            put(-1, second);
            set_status(status, -1);
        });
    }

    u64 done() const;
};

u64 unit::done() const {
    const bool waits = i.op != op_fnstcw && i.op != op_fnstsw && i.op != op_fnclex && i.op != op_fninit && i.op != op_fnstenv &&
                       i.op != op_fnsave;                // p. 232
    if (waits && s.x87_status & x87_es)
        return whole::floating_point_error;
    switch (i.op) {
    case op_fwait: break;

    case op_fadd: arithmetic(add, false, false, false); break;
    case op_faddp: arithmetic(add, false, false, true); break;
    case op_fiadd: arithmetic(add, false, true, false); break;
    case op_fmul: arithmetic(multiply, false, false, false); break;
    case op_fmulp: arithmetic(multiply, false, false, true); break;
    case op_fimul: arithmetic(multiply, false, true, false); break;
    case op_fsub: arithmetic(subtract, false, false, false); break;
    case op_fsubp: arithmetic(subtract, false, false, true); break;
    case op_fisub: arithmetic(subtract, false, true, false); break;
    case op_fsubr: arithmetic(subtract, true, false, false); break;
    case op_fsubrp: arithmetic(subtract, true, false, true); break;
    case op_fisubr: arithmetic(subtract, true, true, false); break;
    case op_fdiv: arithmetic(divide, false, false, false); break;
    case op_fdivp: arithmetic(divide, false, false, true); break;
    case op_fidiv: arithmetic(divide, false, true, false); break;
    case op_fdivr: arithmetic(divide, true, false, false); break;
    case op_fdivrp: arithmetic(divide, true, false, true); break;
    case op_fidivr: arithmetic(divide, true, true, false); break;

    case op_fcom: case op_ftst: compare(false, false, false, 0); break;
    case op_fcomp: compare(false, false, false, 1); break;
    case op_fcompp: compare(false, false, false, 2); break;
    case op_ficom: compare(true, false, false, 0); break;
    case op_ficomp: compare(true, false, false, 1); break;
    case op_fucom: compare(false, true, false, 0); break;
    case op_fucomp: compare(false, true, false, 1); break;
    case op_fucompp: compare(false, true, false, 2); break;
    case op_fcomi: compare(false, false, true, 0); break;
    case op_fcomip: compare(false, false, true, 1); break;
    case op_fucomi: compare(false, true, true, 0); break;
    case op_fucomip: compare(false, true, true, 1); break;

    case op_fld: {
        if (o.kind == x87_register) {
            const x87_value v = st(o.reg);
            push(p18_x87_moved(v.significand, v.sign_exponent, words(empty(o.reg), full(-1))));
            break;
        }
        const source v = from_memory(false);
        const u64 word = words(false, full(-1), v.denormal);
        push(o.size == 80 ? p18_x87_moved(v.value.significand, v.value.sign_exponent, word)
                          : p18_x87_loaded(v.value.significand, v.value.sign_exponent, word));
        break;
    }
    case op_fild: {
        const x87_value v = from_memory(true).value;
        push(p18_x87_moved(v.significand, v.sign_exponent, words(false, full(-1))));
        break;
    }
    case op_fbld: {
        const x87_value from = from_memory(false).value, v = given(p18_x87_from_decimal(from.significand, from.sign_exponent)).value();
        push(p18_x87_moved(v.significand, v.sign_exponent, words(false, full(-1))));
        break;
    }
    case op_fld1: load_constant(0x3FFF, 0x8000000000000000); break;
    case op_fldl2t: load_constant(0x4000, 0xD49A784BCD1B8AFE, false, true); break;
    case op_fldl2e: load_constant(0x3FFF, 0xB8AA3B295C17F0BC, true); break;
    case op_fldpi: load_constant(0x4000, 0xC90FDAA22168C235, true); break;
    case op_fldlg2: load_constant(0x3FFD, 0x9A209A84FBCFF799, true); break;
    case op_fldln2: load_constant(0x3FFE, 0xB17217F7D1CF79AC, true); break;
    case op_fldz: load_constant(0, 0); break;
    case op_fst: store_real(false); break;
    case op_fstp: store_real(true); break;
    case op_fist: store_integer(false, false); break;
    case op_fistp: store_integer(false, true); break;
    case op_fisttp: store_integer(true, true); break;
    case op_fbstp: store_decimal(); break;

    case op_fcmovb: move_if(0); break;
    case op_fcmovnb: move_if(1); break;
    case op_fcmove: move_if(2); break;
    case op_fcmovne: move_if(3); break;
    case op_fcmovbe: move_if(4); break;
    case op_fcmovnbe: move_if(5); break;
    case op_fcmovu: move_if(6); break;
    case op_fcmovnu: move_if(7); break;
    case op_fxch: exchange(); break;
    case op_fchs: case op_fabs: {
        const x87_value v = st(0);
        replace(0, p18_x87_moved(v.significand, i.op == op_fchs ? v.sign_exponent ^ 0x8000 : v.sign_exponent & 0x7FFF, words(empty(0))));
        break;
    }
    case op_fsqrt: replace(0, p18_x87_root(st(0).significand, st(0).sign_exponent, words(empty(0)))); break;
    case op_frndint: replace(0, p18_x87_to_integral(st(0).significand, st(0).sign_exponent, words(empty(0)))); break;
    case op_fscale: case op_fprem: case op_fprem1: {
        const x87_value a = st(0), b = st(1);
        const u64 word = words(empty(0) || empty(1));
        replace(0, i.op == op_fscale ? p18_x87_scale(a.significand, a.sign_exponent, b.significand, b.sign_exponent, word)
                                     : p18_x87_remainder(a.significand, a.sign_exponent, b.significand, b.sign_exponent, i.op == op_fprem1, word));
        break;
    }
    case op_fxtract: {
        const x87_value v = st(0);
        const u64 word = words(empty(0), full(-1));
        const given exponent = p18_x87_extract(v.significand, v.sign_exponent, 1, word);
        const given g = p18_x87_extract(v.significand, v.sign_exponent, 0, word);
        end(g, [&](u64 status) {
            put(0, exponent.value());
            put(-1, g.value());
            set_status(status, -1);
        });
        break;
    }
    case op_fxam:
        s.x87_status = (s.x87_status & 0xFFFF & ~u64(x87_conditions)) | p18_x87_examine(st(0).significand, st(0).sign_exponent, empty(0));
        pointers();
        break;
    case op_fincstp: case op_fdecstp:
        set_status(s.x87_status & 0xFFFF & ~u64(x87_c1), i.op == op_fincstp ? 1 : -1);
        pointers();
        break;
    case op_ffree: case op_ffreep:                       // the second pops as well
        clear(o.reg);
        finish(s.x87_status, i.op == op_ffreep);
        pointers();
        break;
    case op_fnop: pointers(); break;

    case op_fldcw: {                                     // an exception that is up and now not masked is pending
        const u64 v = o.kind == memory ? load<u16>(at()) : 0;
        s.x87_control = (v & 0x1F3F) | 0x40;
        s.x87_status = (s.x87_status & 0x7F7F) | (s.x87_status & 0x3F & ~s.x87_control ? x87_es | x87_busy : 0);
        break;
    }
    case op_fnstcw: store<u16>(at(), u16(s.x87_control)); break;
    case op_fnstsw:
        if (o.kind == memory)
            store<u16>(at(), u16(s.x87_status));
        else
            s.gpr[0] = (s.gpr[0] & ~u64{0xFFFF}) | (s.x87_status & 0xFFFF);
        break;
    case op_fnclex: s.x87_status &= 0x7F00; break;
    case op_fninit:
        s.x87_control = x87_initial_control;
        s.x87_status = s.x87_tag = s.x87_ip = s.x87_dp = s.x87_opcode = 0;
        break;
    case op_fnstenv: case op_fnsave: p18_x87_save(&s, at(), i.op == op_fnsave, o.size == 112 || o.size == 752); break;
    case op_fldenv: case op_frstor: p18_x87_restore(&s, at(), i.op == op_frstor, o.size == 112 || o.size == 752); break;

    case op_fsin: case op_fcos:
        replace(0, p18_x87_sine(st(0).significand, st(0).sign_exponent, i.op == op_fcos, words(empty(0))));
        break;
    case op_f2xm1: replace(0, p18_x87_power(st(0).significand, st(0).sign_exponent, words(empty(0)))); break;
    case op_fsincos: {                                   // C1 is that of the cosine, the last to be stored
        const x87_value v = st(0);
        const u64 word = words(empty(0), full(-1));
        given sine = p18_x87_sine(v.significand, v.sign_exponent, 0, word);
        const given cosine = p18_x87_sine(v.significand, v.sign_exponent, 1, word);
        sine.upper = (sine.upper & ~(u64{x87_c1} << out_status)) | (cosine.upper & ~u64{0xFFFF});
        replace_and_push(sine, cosine.value());
        break;
    }
    case op_fptan: {                                     // 1 is pushed, but for a NaN and what gives one: p. 1075
        const given g = p18_x87_tangent(st(0).significand, st(0).sign_exponent, words(empty(0), full(-1)));
        const bool is_nan = (g.upper & 0x7FFF) == 0x7FFF;
        replace_and_push(g, is_nan ? g.value() : x87_value{u64{1} << 63, 0x3FFF});
        break;
    }
    case op_fpatan: case op_fyl2x: case op_fyl2xp1: {
        const x87_value a = st(0), b = st(1);
        const u64 word = words(empty(0) || empty(1));
        replace(1, i.op == op_fpatan
                       ? p18_x87_arctangent(a.significand, a.sign_exponent, b.significand, b.sign_exponent, word)
                       : p18_x87_logarithm(a.significand, a.sign_exponent, b.significand, b.sign_exponent, i.op == op_fyl2xp1, word), true);
        break;
    }
    }
    return 0;
}

}  // namespace

u64 whole_x87(state &s, const whole_instruction &w) { return unit{s, w, w.x, w.x.operands[0]}.done(); }

}  // namespace p18
