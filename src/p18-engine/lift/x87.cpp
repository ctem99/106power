// The family `x87` of instructions.tsv: all of the x87 but what routines the transcendental functions need. Page numbers
// are those of the PDF of Intel's combined manual, 325462. The arithmetic is in routines/x87.cpp, each of them a function of
// its arguments; the short ways of those that only move, load or compare are inlined from there.
//
// Every instruction but the control ones goes the same way: a pending exception first (p. 232), the operands, the routine,
// then what it stores, unless an exception that is not masked keeps it from that (p. 235 to 238), then the pointers to
// the instruction and the operand. A register is found by TOP when it runs.
#include <llvm/IR/MDBuilder.h>

#include "lift.h"
#include "routines/x87.h"

namespace p18 {

using llvm::BasicBlock;
using llvm::Value;

namespace {

enum : u32 { floating_point_error = 16 };

struct x87_number {
    Value *significand, *se;
};

struct constant {
    u16 op;
    u64 se, significand;  // to nearest
    s64 down, up;         // what another rounding adds in the last place, p. 1058
};
// log2 10, log2 e, pi, log10 2 and ln 2 in 64 bits
const constant constants[] = {
    {op_fld1, 0x3FFF, 0x8000000000000000, 0, 0},   {op_fldl2t, 0x4000, 0xD49A784BCD1B8AFE, 0, 1},
    {op_fldl2e, 0x3FFF, 0xB8AA3B295C17F0BC, -1, 0}, {op_fldpi, 0x4000, 0xC90FDAA22168C235, -1, 0},
    {op_fldlg2, 0x3FFD, 0x9A209A84FBCFF799, -1, 0}, {op_fldln2, 0x3FFE, 0xB17217F7D1CF79AC, -1, 0},
    {op_fldz, 0, 0, 0, 0},
};

class x87_unit {
public:
    x87_unit(frame &f, const insn &i) : f(f), i(i), ir(f.ir) {
        control = f.field(offsetof(state, x87_control), ir.getInt64Ty());
        status = f.field(offsetof(state, x87_status), ir.getInt64Ty());
        tag = f.field(offsetof(state, x87_tag), ir.getInt64Ty());
    }

    void wait() { f.trap_if(ir.CreateIsNotNull(bits(status, x87_es)), floating_point_error); }

    outcome lift();

private:
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    Value *control, *status, *tag;

    Value *number(u64 v) { return f.number(64, v); }
    Value *bits(Value *v, u64 mask) { return ir.CreateAnd(v, number(mask)); }
    Value *shifted(Value *v, u32 by) { return ir.CreateLShr(v, by); }
    Value *wide(Value *v) { return ir.CreateZExt(v, ir.getInt64Ty()); }

    // registers: n is that of ST(n), -1 the one a push takes
    Value *physical(int n) { return bits(ir.CreateAdd(shifted(status, 11), number(u64(s64(n)))), 7); }
    Value *place(Value *r, u32 half) {
        return ir.CreateAdd(ir.CreateShl(r, 4), number(offsetof(state, x87) + 8 * half));
    }
    x87_number st(int n) {
        Value *r = physical(n);
        return {f.field(place(r, 0), ir.getInt64Ty()), f.field(place(r, 1), ir.getInt64Ty())};
    }
    Value *full(int n) { return bits(ir.CreateLShr(tag, physical(n)), 1); }
    Value *empty(int n) { return ir.CreateXor(full(n), number(1)); }
    void put(int n, x87_number v) {
        Value *r = physical(n);
        f.set_field(place(r, 0), v.significand);
        f.set_field(place(r, 1), v.se);
    }
    Value *tagged(Value *t, int n, bool is_full) {
        Value *bit = ir.CreateShl(number(1), physical(n));
        return is_full ? ir.CreateOr(t, bit) : ir.CreateAnd(t, ir.CreateNot(bit));
    }
    void set_tag(Value *t) { f.set_field(offsetof(state, x87_tag), t); }
    void set_status(Value *s) { f.set_field(offsetof(state, x87_status), s); }
    static constexpr u64 without_top = 0xFFFF & ~u64{0x3800};
    Value *moved_top(Value *s, int by) {
        return by ? ir.CreateOr(bits(s, without_top), ir.CreateShl(physical(by), 11)) : s;
    }

    Value *words(Value *underflow = nullptr, Value *overflow = nullptr, u64 more = 0) {
        Value *w = ir.CreateOr(control, ir.CreateShl(status, in_status));
        if (underflow)
            w = ir.CreateOr(w, ir.CreateShl(underflow, in_underflow));
        if (overflow)
            w = ir.CreateOr(w, ir.CreateShl(overflow, in_overflow));
        return more ? ir.CreateOr(w, number(more)) : w;
    }

    struct given {
        Value *lower, *upper;
        x87_number value;
    };
    given call(const char *routine, llvm::ArrayRef<Value *> arguments) {
        Value *v = f.call(routine, ir.getInt128Ty(), arguments);
        given g;
        g.lower = ir.CreateTrunc(v, ir.getInt64Ty());
        g.upper = ir.CreateTrunc(ir.CreateLShr(v, 64), ir.getInt64Ty());
        g.value = {g.lower, bits(g.upper, 0xFFFF)};
        return g;
    }

    struct source {
        x87_number value;
        Value *denormal;      // to be or'ed into the words, or null
    };
    // 32 and 64 bits as a number or, with `integer`, 16 to 64 bits as an integer; the 80 bits of a register's own form
    source from_memory(const operand &o, bool integer) {
        Value *at = f.address(o);
        if (o.size == 80) {
            Value *s = f.guest_load(at, 64), *se = f.guest_load(ir.CreateAdd(at, number(8)), 16);
            return {{s, wide(se)}, nullptr};
        }
        Value *v = f.guest_load(at, o.size);
        if (integer)
            return {call("p18_x87_from_integer", {ir.CreateSExt(v, ir.getInt64Ty())}).value, nullptr};
        given g = call(o.size == 32 ? "p18_x87_from_single" : "p18_x87_from_double", {wide(v)});
        return {g.value, ir.CreateShl(bits(shifted(g.upper, 16), 1), in_denormal)};
    }

    // The end of an instruction that is not a control one. `store` runs where the result is to be stored: memory first, then
    // registers, tag and status, which it is given. Without a routine that can find an exception `upper` is null.
    void end(Value *upper, Value *new_status, const std::function<void(Value *)> &store) {
        BasicBlock *after = nullptr;
        if (upper) {
            BasicBlock *stopped = f.new_block(), *stored = f.new_block();
            after = f.new_block();
            ir.CreateCondBr(ir.CreateIsNotNull(bits(upper, u64{1} << out_nothing)), stopped, stored, seldom());
            ir.SetInsertPoint(stopped);
            set_status(new_status);
            ir.CreateBr(after);
            ir.SetInsertPoint(stored);
        }
        store(new_status);
        if (upper) {
            ir.CreateBr(after);
            ir.SetInsertPoint(after);
        }
        f.set_field(offsetof(state, x87_ip), number(f.pc));
        if (i.count && i.operands[i.count - 1].kind == memory)
            f.set_field(offsetof(state, x87_dp), f.offset(i.operands[i.count - 1]));
        if (upper) {
            BasicBlock *pending = f.new_block(), *next = f.new_block();
            ir.CreateCondBr(ir.CreateIsNotNull(bits(new_status, x87_es)), pending, next, seldom());
            ir.SetInsertPoint(pending);
            f.set_field(offsetof(state, x87_opcode), number(opcode()));
            ir.CreateBr(next);
            ir.SetInsertPoint(next);
        }
    }
    void end(const given &g, const std::function<void(Value *)> &store) { end(g.upper, status_of(g.upper), store); }
    Value *status_of(Value *upper) { return bits(shifted(upper, out_status), 0xFFFF); }
    llvm::MDNode *seldom() { return llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights(); }

    // the lower 3 bits of the first byte after the prefixes, and the second: p. 218
    u64 opcode() {
        const u8 *b = f.guest_bytes(f.pc, i.length);
        for (u32 k = 0; b && k + 1 < i.length; k++)
            if (b[k] >> 3 == 0xD8 >> 3)
                return u64(b[k] & 7) << 8 | b[k + 1];
        return 0;
    }

    void push(const given &g) {
        end(g, [&](Value *s) {
            put(-1, g.value);
            set_tag(tagged(tag, -1, true));
            set_status(moved_top(s, -1));
        });
    }
    void replace(int n, const given &g, bool pops = false) {
        end(g, [&](Value *s) {
            put(n, g.value);
            tag = tagged(tag, n, true);                  // it was empty when the stack fault was masked
            set_tag(tag);
            finish_pops(s, pops);
        });
    }
    void finish_pops(Value *s, u32 pops) {
        if (pops) {
            Value *t = tag;
            for (u32 k = 0; k < pops; k++)
                t = tagged(t, k, false);
            set_tag(t);
        }
        set_status(moved_top(s, pops));
    }

    given arithmetic(u32 kind, bool reversed, x87_number a, x87_number b, Value *w);
    void two_operands(u32 kind, bool reversed, bool integer, bool pops);
    void compare(bool integer, bool quiet, bool to_flags, u32 pops);
    void store_real(bool pops);
    void store_integer(bool truncated, bool pops);
    void store_decimal();
};

enum : u32 { add, multiply, subtract, divide };

x87_unit::given x87_unit::arithmetic(u32 kind, bool reversed, x87_number a, x87_number b, Value *w) {
    if (reversed)
        std::swap(a, b);
    switch (kind) {
    case multiply: return call("p18_x87_multiply", {a.significand, a.se, b.significand, b.se, w});
    case divide: return call("p18_x87_divide", {a.significand, a.se, b.significand, b.se, w});
    default: return call("p18_x87_add", {a.significand, a.se, b.significand, b.se, number(kind == subtract ? 0x8000 : 0), w});
    }
}

// destination := destination op source; reversed: source op destination
void x87_unit::two_operands(u32 kind, bool reversed, bool integer, bool pops) {
    int to = 0;
    source b;
    Value *nothing;
    if (i.operands[0].kind == memory) {
        b = from_memory(i.operands[0], integer);
        nothing = empty(0);
    } else {
        to = i.operands[0].reg;
        const int from = i.operands[1].reg;
        b = {st(from), nullptr};
        nothing = ir.CreateOr(empty(to), empty(from));
    }
    Value *w = words(nothing);
    if (b.denormal)
        w = ir.CreateOr(w, b.denormal);
    replace(to, arithmetic(kind, reversed, st(to), b.value, w), pops);
}

// ST(0) against the operand, ST(1) when there is none, or +0 for ftst
void x87_unit::compare(bool integer, bool quiet, bool to_flags, u32 pops) {
    source b = {{number(0), number(0)}, nullptr};
    Value *nothing = empty(0);
    if (i.count && i.operands[0].kind == memory) {
        b = from_memory(i.operands[0], integer);
    } else if (i.op != op_ftst) {
        const int from = i.count ? i.operands[i.count - 1].reg : 1;
        b = {st(from), nullptr};
        nothing = ir.CreateOr(nothing, empty(from));
    }
    Value *w = words(nothing, nullptr, (quiet ? u64{1} << in_quiet : 0) | (to_flags ? u64{1} << in_keep_c1 : 0));
    if (b.denormal)
        w = ir.CreateOr(w, b.denormal);
    x87_number a = st(0);
    Value *upper = f.call("p18_x87_compare", ir.getInt64Ty(), {a.significand, a.se, b.value.significand, b.value.se, w});
    Value *relation = shifted(upper, out_relation);
    end(upper, status_of(upper), [&](Value *s) {
        if (to_flags)
            f.set_eflags(relation, six_flags);           // CF, PF and ZF; the others are 0, p. 1037
        else
            s = ir.CreateOr(bits(s, 0xFFFF & ~u64(x87_c0 | x87_c2 | x87_c3)), ir.CreateShl(relation, 8));
        finish_pops(s, pops);
    });
}

void x87_unit::store_real(bool pops) {
    const operand &o = i.operands[0];
    x87_number v = st(0);
    if (o.kind == x87_register) {
        given g = call("p18_x87_moved", {v.significand, v.se, words(empty(0))});
        end(g, [&](Value *s) {
            put(o.reg, g.value);
            Value *t = tagged(tag, o.reg, true);
            set_tag(pops ? tagged(t, 0, false) : t);
            set_status(moved_top(s, pops));
        });
        return;
    }
    Value *at = f.address(o);
    given g = o.size == 80 ? call("p18_x87_moved", {v.significand, v.se, words(empty(0))})
                           : call("p18_x87_narrowed", {v.significand, v.se, number(o.size), words(empty(0))});
    end(g, [&](Value *s) {
        f.guest_store(at, o.size == 32 ? ir.CreateTrunc(g.lower, ir.getInt32Ty()) : g.lower);
        if (o.size == 80)
            f.guest_store(ir.CreateAdd(at, number(8)), ir.CreateTrunc(g.upper, ir.getInt16Ty()));
        finish_pops(s, pops);
    });
}

void x87_unit::store_integer(bool truncated, bool pops) {
    const operand &o = i.operands[0];
    Value *at = f.address(o);
    x87_number v = st(0);
    given g = call("p18_x87_to_integer", {v.significand, v.se, number(o.size), words(empty(0), nullptr, truncated ? 0xC00 : 0)});
    end(g, [&](Value *s) {
        f.guest_store(at, ir.CreateTrunc(g.lower, ir.getIntNTy(o.size)));
        finish_pops(s, pops);
    });
}

void x87_unit::store_decimal() {
    Value *at = f.address(i.operands[0]);
    x87_number v = st(0);
    given g = call("p18_x87_to_decimal", {v.significand, v.se, words(empty(0))});
    end(g, [&](Value *s) {
        f.guest_store(at, g.lower);
        f.guest_store(ir.CreateAdd(at, number(8)), ir.CreateTrunc(g.upper, ir.getInt16Ty()));
        finish_pops(s, 1);
    });
}

outcome x87_unit::lift() {
    const operand &o = i.operands[0];
    const u64 no_c1 = 0xFFFF & ~u64(x87_c1);
    switch (i.op) {
    case op_fwait: return outcome::translated;

    case op_fadd: two_operands(add, false, false, false); break;
    case op_faddp: two_operands(add, false, false, true); break;
    case op_fiadd: two_operands(add, false, true, false); break;
    case op_fmul: two_operands(multiply, false, false, false); break;
    case op_fmulp: two_operands(multiply, false, false, true); break;
    case op_fimul: two_operands(multiply, false, true, false); break;
    case op_fsub: two_operands(subtract, false, false, false); break;
    case op_fsubp: two_operands(subtract, false, false, true); break;
    case op_fisub: two_operands(subtract, false, true, false); break;
    case op_fsubr: two_operands(subtract, true, false, false); break;
    case op_fsubrp: two_operands(subtract, true, false, true); break;
    case op_fisubr: two_operands(subtract, true, true, false); break;
    case op_fdiv: two_operands(divide, false, false, false); break;
    case op_fdivp: two_operands(divide, false, false, true); break;
    case op_fidiv: two_operands(divide, false, true, false); break;
    case op_fdivr: two_operands(divide, true, false, false); break;
    case op_fdivrp: two_operands(divide, true, false, true); break;
    case op_fidivr: two_operands(divide, true, true, false); break;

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
            x87_number v = st(o.reg);
            push(call("p18_x87_moved", {v.significand, v.se, words(empty(o.reg), full(-1))}));
            break;
        }
        source v = from_memory(o, false);
        Value *w = words(nullptr, full(-1));
        push(o.size == 80 ? call("p18_x87_moved", {v.value.significand, v.value.se, w})
                          : call("p18_x87_loaded", {v.value.significand, v.value.se, ir.CreateOr(w, v.denormal)}));
        break;
    }
    case op_fild: {
        x87_number v = from_memory(o, true).value;
        push(call("p18_x87_moved", {v.significand, v.se, words(nullptr, full(-1))}));
        break;
    }
    case op_fbld: {
        x87_number v = from_memory(o, false).value;
        v = call("p18_x87_from_decimal", {v.significand, v.se}).value;
        push(call("p18_x87_moved", {v.significand, v.se, words(nullptr, full(-1))}));
        break;
    }
    case op_fld1: case op_fldl2t: case op_fldl2e: case op_fldpi: case op_fldlg2: case op_fldln2: case op_fldz:
        for (const constant &c : constants) {
            if (c.op != i.op)
                continue;
            Value *s = number(c.significand);
            if (c.down) {                                // down and to zero are the settings with bit 10
                s = ir.CreateSub(s, bits(shifted(control, 10), 1));
            } else if (c.up) {
                s = ir.CreateAdd(s, wide(ir.CreateICmpEQ(bits(control, 0xC00), number(0x800))));
            }
            push(call("p18_x87_moved", {s, number(c.se), words(nullptr, full(-1))}));
        }
        break;
    case op_fst: store_real(false); break;
    case op_fstp: store_real(true); break;
    case op_fist: store_integer(false, false); break;
    case op_fistp: store_integer(false, true); break;
    case op_fisttp: store_integer(true, true); break;
    case op_fbstp: store_decimal(); break;

    case op_fcmovb: case op_fcmovnb: case op_fcmove: case op_fcmovne: case op_fcmovbe: case op_fcmovnbe: case op_fcmovu: case op_fcmovnu: {
        const u32 number_of = i.op == op_fcmovb ? 2 : i.op == op_fcmovnb ? 3 : i.op == op_fcmove ? 4 : i.op == op_fcmovne ? 5
                            : i.op == op_fcmovbe ? 6 : i.op == op_fcmovnbe ? 7 : i.op == op_fcmovu ? 10 : 11;
        const int from = i.operands[i.count - 1].reg;
        x87_number a = st(0), b = st(from);
        Value *when = f.condition(number_of);
        Value *nothing = empty(from);                    // the source, moved or not: p. 234
        Value *w = words(nothing, nullptr, u64{1} << in_keep_c1);
        given g = call("p18_x87_moved", {ir.CreateSelect(when, b.significand, a.significand), ir.CreateSelect(when, b.se, a.se), w});
        end(g, [&](Value *s) {
            put(0, g.value);
            set_tag(ir.CreateSelect(ir.CreateOr(when, ir.CreateIsNotNull(nothing)), tagged(tag, 0, true), tag));
            set_status(s);
        });
        break;
    }
    case op_fxch: {
        const int other = o.reg;
        x87_number a = st(0), b = st(other);
        Value *w = words(ir.CreateOr(empty(0), empty(other)));
        given x = call("p18_x87_moved", {a.significand, a.se, words(empty(0))}), y = call("p18_x87_moved", {b.significand, b.se, words(empty(other))});
        given g = call("p18_x87_moved", {number(0), number(0), w});
        end(g, [&](Value *s) {
            put(0, y.value);
            put(other, x.value);
            set_tag(tagged(tagged(tag, 0, true), other, true));
            set_status(s);
        });
        break;
    }
    case op_fchs: case op_fabs: {
        x87_number v = st(0);
        Value *se = i.op == op_fchs ? ir.CreateXor(v.se, number(0x8000)) : bits(v.se, 0x7FFF);
        given g = call("p18_x87_moved", {v.significand, se, words(empty(0))});
        end(g, [&](Value *s) {
            put(0, g.value);
            set_tag(tagged(tag, 0, true));
            set_status(s);
        });
        break;
    }
    case op_fsqrt: case op_frndint: {
        x87_number v = st(0);
        replace(0, call(i.op == op_fsqrt ? "p18_x87_root" : "p18_x87_to_integral", {v.significand, v.se, words(empty(0))}));
        break;
    }
    case op_fscale: case op_fprem: case op_fprem1: {
        x87_number a = st(0), b = st(1);
        Value *w = words(ir.CreateOr(empty(0), empty(1)));
        replace(0, i.op == op_fscale ? call("p18_x87_scale", {a.significand, a.se, b.significand, b.se, w})
                                     : call("p18_x87_remainder", {a.significand, a.se, b.significand, b.se, number(i.op == op_fprem1), w}));
        break;
    }
    case op_fxtract: {
        x87_number v = st(0);
        Value *w = words(empty(0), full(-1));
        given exponent = call("p18_x87_extract", {v.significand, v.se, number(1), w});
        given g = call("p18_x87_extract", {v.significand, v.se, number(0), w});
        end(g, [&](Value *s) {
            put(0, exponent.value);
            put(-1, g.value);
            set_tag(tagged(tagged(tag, 0, true), -1, true));
            set_status(moved_top(s, -1));
        });
        break;
    }
    case op_fxam: {
        x87_number v = st(0);
        Value *c = f.call("p18_x87_examine", ir.getInt64Ty(), {v.significand, v.se, empty(0)});
        end(nullptr, ir.CreateOr(bits(status, 0xFFFF & ~u64(x87_conditions)), c), [&](Value *s) { set_status(s); });
        break;
    }
    case op_fincstp: case op_fdecstp:
        end(nullptr, bits(status, no_c1), [&](Value *s) { set_status(moved_top(s, i.op == op_fincstp ? 1 : -1)); });
        break;
    case op_ffree: end(nullptr, status, [&](Value *) { set_tag(tagged(tag, o.reg, false)); }); break;
    case op_fnop: end(nullptr, status, [](Value *) {}); break;

    case op_fldcw: {
        Value *c = ir.CreateOr(bits(wide(f.read(o)), 0x1F3F), number(0x40));
        f.set_field(offsetof(state, x87_control), c);
        Value *pending = ir.CreateIsNotNull(ir.CreateAnd(bits(status, 0x3F), ir.CreateNot(c)));
        set_status(ir.CreateOr(bits(status, 0x7F7F), ir.CreateSelect(pending, number(x87_es | x87_busy), number(0))));
        break;
    }
    case op_fnstcw: f.write(o, ir.CreateTrunc(control, ir.getInt16Ty())); break;
    case op_fnstsw: f.write(o, ir.CreateTrunc(status, ir.getInt16Ty())); break;
    case op_fnclex: set_status(bits(status, 0x7F00)); break;
    case op_fninit:
        f.set_field(offsetof(state, x87_control), number(x87_initial_control));
        for (u64 at : {offsetof(state, x87_status), offsetof(state, x87_tag), offsetof(state, x87_ip), offsetof(state, x87_dp), offsetof(state, x87_opcode)})
            f.set_field(at, number(0));
        break;
    case op_fnstenv: case op_fnsave:
        f.call_with_state("p18_x87_save", ir.getVoidTy(), {f.address(o), number(i.op == op_fnsave)}, false);
        break;
    case op_fldenv: case op_frstor:
        f.call_with_state("p18_x87_restore", ir.getVoidTy(), {f.address(o), number(i.op == op_frstor)}, false);
        break;
    default: llvm::report_fatal_error("the x87 has no such operation");
    }
    return outcome::translated;
}

bool is_known(const insn &i) {
    switch (i.op) {
    case op_fnstenv: case op_fldenv: return i.operands[0].size == 224;           // the 16-bit format is not done
    case op_fnsave: case op_frstor: return i.operands[0].size == 864;
    default: return true;
    }
}

bool is_waiting(u16 op) {                                // p. 232
    return op != op_fnstcw && op != op_fnstsw && op != op_fnclex && op != op_fninit && op != op_fnstenv && op != op_fnsave;
}

}  // namespace

outcome lift_x87(frame &f, const insn &i) {
    if (!is_known(i))
        return outcome::not_translated;
    x87_unit unit(f, i);
    if (is_waiting(i.op))
        unit.wait();
    return unit.lift();
}

}  // namespace p18
