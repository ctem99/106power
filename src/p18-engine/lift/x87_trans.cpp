// The family `x87_trans` of instructions.tsv: the transcendental functions of the x87. Page numbers are those of the PDF of
// Intel's combined manual, 325462. The functions are in routines/x87_trans.cpp; the way of an instruction is that of
// lift/x87.cpp: a pending exception first (p. 232), the operands, the routine, then what it stores, unless an exception that is
// not masked keeps it from that (p. 235 to 238), then the pointer to the instruction.
#include <llvm/IR/MDBuilder.h>

#include "lift.h"
#include "routines/x87.h"

namespace p18 {

using llvm::BasicBlock;
using llvm::Value;

namespace {

enum : u32 { floating_point_error = 16 };

class function_unit {
public:
    function_unit(frame &f, const insn &i) : f(f), i(i), ir(f.ir) {
        control = f.field(offsetof(state, x87_control), ir.getInt64Ty());
        status = f.field(offsetof(state, x87_status), ir.getInt64Ty());
        tag = f.field(offsetof(state, x87_tag), ir.getInt64Ty());
    }
    void lift();

private:
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    Value *control, *status, *tag;

    struct x87_number {
        Value *significand, *se;
    };
    struct given {
        x87_number value;
        Value *upper;
    };

    Value *number(u64 v) { return f.number(64, v); }
    Value *bits(Value *v, u64 mask) { return ir.CreateAnd(v, number(mask)); }

    // n is that of ST(n), -1 the register a push takes
    Value *physical(int n) { return bits(ir.CreateAdd(ir.CreateLShr(status, 11), number(u64(s64(n)))), 7); }
    Value *place(int n, u32 half) { return ir.CreateAdd(ir.CreateShl(physical(n), 4), number(offsetof(state, x87) + 8 * half)); }
    x87_number st(int n) { return {f.field(place(n, 0), ir.getInt64Ty()), f.field(place(n, 1), ir.getInt64Ty())}; }
    Value *full(int n) { return bits(ir.CreateLShr(tag, physical(n)), 1); }
    Value *empty(int n) { return ir.CreateXor(full(n), number(1)); }
    void put(int n, x87_number v) {
        f.set_field(place(n, 0), v.significand);
        f.set_field(place(n, 1), v.se);
        tag = ir.CreateOr(tag, ir.CreateShl(number(1), physical(n)));
        f.set_field(offsetof(state, x87_tag), tag);
    }
    void set_status(Value *s, int by) {                  // TOP moved by that much
        if (by)
            s = ir.CreateOr(bits(s, 0xFFFF & ~u64{0x3800}), ir.CreateShl(physical(by), 11));
        f.set_field(offsetof(state, x87_status), s);
    }

    Value *words(Value *underflow, Value *overflow = nullptr) {
        Value *w = ir.CreateOr(ir.CreateOr(control, ir.CreateShl(status, in_status)), ir.CreateShl(underflow, in_underflow));
        return overflow ? ir.CreateOr(w, ir.CreateShl(overflow, in_overflow)) : w;
    }
    given call(const char *routine, llvm::ArrayRef<Value *> arguments) {
        Value *v = f.call(routine, ir.getInt128Ty(), arguments);
        Value *upper = ir.CreateTrunc(ir.CreateLShr(v, 64), ir.getInt64Ty());
        return {{ir.CreateTrunc(v, ir.getInt64Ty()), bits(upper, 0xFFFF)}, upper};
    }

    // if (condition) then(), else otherwise()
    void choose(Value *condition, bool is_seldom, const std::function<void()> &then, const std::function<void()> &otherwise) {
        BasicBlock *yes = f.new_block(), *no = f.new_block(), *after = f.new_block();
        ir.CreateCondBr(condition, yes, no, is_seldom ? llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights() : nullptr);
        ir.SetInsertPoint(yes);
        then();
        ir.CreateBr(after);
        ir.SetInsertPoint(no);
        otherwise();
        ir.CreateBr(after);
        ir.SetInsertPoint(after);
    }

    // `upper`: what the routine makes of the status and whether the result is to be stored, which `store` does
    void end(Value *upper, const std::function<void(Value *)> &store) {
        Value *s = bits(ir.CreateLShr(upper, out_status), 0xFFFF);
        choose(ir.CreateIsNotNull(bits(upper, u64{1} << out_nothing)), true, [&] { set_status(s, 0); }, [&] { store(s); });
        f.set_field(offsetof(state, x87_ip), number(f.pc));
        choose(ir.CreateIsNotNull(bits(s, x87_es)), true, [&] { f.set_field(offsetof(state, x87_opcode), number(opcode())); }, [] {});
    }

    // the lower 3 bits of the first byte after the prefixes, and the second: p. 218
    u64 opcode() {
        const u8 *b = f.guest_bytes(f.pc, i.length);
        for (u32 k = 0; b && k + 1 < i.length; k++)
            if (b[k] >> 3 == 0xD8 >> 3)
                return u64(b[k] & 7) << 8 | b[k + 1];
        return 0;
    }

    void replace(const given &g) {
        end(g.upper, [&](Value *s) {
            put(0, g.value);
            set_status(s, 0);
        });
    }
    // The result goes to ST(0), what is pushed after it is `second`; without the push when the angle is out of range (p. 1074).
    void replace_and_push(const given &g, x87_number second) {
        end(g.upper, [&](Value *s) {
            choose(ir.CreateIsNotNull(bits(s, x87_c2)), true, [&] { set_status(s, 0); }, [&] {
                put(0, g.value);
                put(-1, second);
                set_status(s, -1);
            });
        });
    }
    // The result goes to ST(1), then a pop
    void replace_and_pop(const given &g) {
        end(g.upper, [&](Value *s) {
            put(1, g.value);
            f.set_field(offsetof(state, x87_tag), ir.CreateAnd(tag, ir.CreateNot(ir.CreateShl(number(1), physical(0)))));
            set_status(s, 1);
        });
    }
};

void function_unit::lift() {
    f.trap_if(ir.CreateIsNotNull(bits(status, x87_es)), floating_point_error);
    const x87_number a = st(0);
    switch (i.op) {
    case op_fsin: case op_fcos:
        replace(call("p18_x87_sine", {a.significand, a.se, number(i.op == op_fcos), words(empty(0))}));
        break;
    case op_f2xm1: replace(call("p18_x87_power", {a.significand, a.se, words(empty(0))})); break;
    case op_fsincos: {                                   // C1 is that of the cosine, the last to be stored
        Value *w = words(empty(0), full(-1));
        given sine = call("p18_x87_sine", {a.significand, a.se, number(0), w});
        const given cosine = call("p18_x87_sine", {a.significand, a.se, number(1), w});
        sine.upper = ir.CreateOr(bits(sine.upper, ~(u64{x87_c1} << out_status)), cosine.upper);
        replace_and_push(sine, cosine.value);
        break;
    }
    case op_fptan: {
        Value *w = words(empty(0), full(-1));
        const given g = call("p18_x87_tangent", {a.significand, a.se, w});
        // 1 is pushed, but for a NaN and what gives one: p. 1075
        Value *is_nan = ir.CreateICmpUGT(bits(g.value.se, 0x7FFF), number(0x7FFE));
        replace_and_push(g, {ir.CreateSelect(is_nan, g.value.significand, number(u64{1} << 63)),
                             ir.CreateSelect(is_nan, g.value.se, number(0x3FFF))});
        break;
    }
    case op_fpatan: case op_fyl2x: case op_fyl2xp1: {
        const x87_number b = st(1);
        Value *w = words(ir.CreateOr(empty(0), empty(1)));
        replace_and_pop(i.op == op_fpatan
                            ? call("p18_x87_arctangent", {a.significand, a.se, b.significand, b.se, w})
                            : call("p18_x87_logarithm", {a.significand, a.se, b.significand, b.se, number(i.op == op_fyl2xp1), w}));
        break;
    }
    default: llvm::report_fatal_error("the x87 has no such function");
    }
}

}  // namespace

outcome lift_x87_trans(frame &f, const insn &i) {
    function_unit(f, i).lift();
    return outcome::translated;
}

}  // namespace p18
