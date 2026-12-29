// The family `system` of forms.tsv: calls of the system, breakpoints, barriers, hints, the flags as a whole, and the system registers
// and instructions a program may use.
#include "frame.h"

namespace p18::arm64 {

using llvm::Value;

constexpr u32 name(u32 op0, u32 op1, u32 crn, u32 crm, u32 op2) { return op0 << 14 | op1 << 11 | crn << 7 | crm << 3 | op2; }

enum system_register : u32 {                             // ARM C5.2, D24.2
    nzcv = name(3, 3, 4, 2, 0), dit = name(3, 3, 4, 2, 5), ssbs = name(3, 3, 4, 2, 6),
    fpcr = name(3, 3, 4, 4, 0), fpsr = name(3, 3, 4, 4, 1),
    tpidr = name(3, 3, 13, 0, 2), tpidrro = name(3, 3, 13, 0, 3),
};

static int field_of(u32 reg) {
    switch (reg) {
    case dit: return offsetof(state, dit);
    case ssbs: return offsetof(state, ssbs);
    case fpcr: return offsetof(state, fpcr);
    case fpsr: return offsetof(state, fpsr);
    case tpidr: return offsetof(state, tpidr);
    case tpidrro: return offsetof(state, tpidrro);
    default: return -1;
    }
}

// The bits that can be written; exact.h has those of FPCR and FPSR.
static u64 kept_bits(u32 reg) { return reg == dit ? 1u << 24 : reg == ssbs ? 1u << 12 : ~u64{0}; }

// What of the register a program may see, the counter and the processor's description too, is the runtime's to know.
static outcome move(frame &f, const insn &i) {
    const u32 reg = u32(i.value) | 0x8000;               // op0 is 2 or 3; bit 20 of the word is its upper bit
    const int at = field_of(reg);
    llvm::Type *i64 = f.ir.getInt64Ty();
    if (i.op == op_mrs) {
        Value *v = reg == nzcv ? f.nzcv() : reg == fpsr ? f.call_with_state("p18_arm64_read_fpsr", i64, {}, false) : at >= 0 ? f.field(u64(at), i64) : f.call_with_state("p18_arm64_read_system", i64, {f.number(64, reg)}, false);
        f.set_x(i.rd, v);
    } else if (reg == nzcv) {
        f.set_nzcv(f.x(i.rd));
    } else if (reg == fpcr || reg == fpsr) {
        f.call_with_state(reg == fpcr ? "p18_arm64_write_fpcr" : "p18_arm64_write_fpsr", f.ir.getVoidTy(), {f.x(i.rd)}, false);
        f.look_at_mode();
    } else if (at >= 0 && reg != tpidrro) {
        f.set_field(u64(at), f.ir.CreateAnd(f.x(i.rd), f.number(64, kept_bits(reg))));
    } else {
        f.trap(trap::undefined);
    }
    return outcome::translated;
}

static outcome instruction(frame &f, const insn &i) {
    const u32 what = u32(i.value) & 0x3FFF;              // op1:CRn:CRm:op2
    if (i.op == op_sys && what == (name(0, 3, 7, 4, 1))) {                          // dc zva: 64 bytes of 0
        Value *at = f.ir.CreateAnd(f.x(i.rd), f.number(64, ~u64{63}));
        for (u32 k = 0; k < 64; k += 16)
            f.guest_store(f.ir.CreateAdd(at, f.number(64, k)), llvm::ConstantAggregateZero::get(llvm::FixedVectorType::get(f.ir.getInt64Ty(), 2)));
        return outcome::translated;
    }
    // Writing back or dropping what a cache has changes nothing a program sees; that code was changed the runtime has to know.
    if (i.op == op_sys && what >> 11 == 3 && (what >> 7 & 15) == 7) {
        const u32 crm = what >> 3 & 15;
        if ((what & 7) == 1 && (crm == 10 || crm == 11 || crm == 12 || crm == 13 || crm == 14))      // cvac, cvau, cvap, cvadp, civac
            return outcome::translated;
        if (crm == 5 && (what & 7) == 1) {                                          // ic ivau
            f.call_with_state("p18_arm64_code_changed", f.ir.getVoidTy(), {f.x(i.rd)}, false);
            return outcome::translated;
        }
    }
    f.trap(trap::undefined);
    return outcome::translated;
}

static outcome state_bit(frame &f, const insn &i) {
    const u32 what = u32(i.value);
    switch (i.op) {
    case op_cfinv: f.set_nzcv(f.ir.CreateXor(f.nzcv(), f.number(64, u64{1} << at_c))); return outcome::translated;
    case op_axflag:                                      // ARM C6.2: Z = Z | V, C = C & !V, N and V 0
    case op_xaflag: {                                    // N = !C & !Z, Z = Z & C, C = C | Z, V = !C & Z
        Value *z = f.read_flag(flag::z), *c = f.read_flag(flag::c), *v = f.read_flag(flag::v), *word = f.number(64, 0);
        auto add = [&](Value *bit, u32 at) { word = f.ir.CreateOr(word, f.ir.CreateShl(f.ir.CreateZExt(bit, f.ir.getInt64Ty()), at)); };
        if (i.op == op_axflag) {
            add(f.ir.CreateOr(z, v), at_z);
            add(f.ir.CreateAnd(c, f.ir.CreateNot(v)), at_c);
        } else {
            add(f.ir.CreateNot(f.ir.CreateOr(c, z)), at_n);
            add(f.ir.CreateAnd(z, c), at_z);
            add(f.ir.CreateOr(c, z), at_c);
            add(f.ir.CreateAnd(f.ir.CreateNot(c), z), at_v);
        }
        f.set_nzcv(word);
        return outcome::translated;
    }
    default: {                                           // msr of an immediate: op1 and op2 name the field, CRm is the number
        const u32 op1 = what >> 11 & 7, op2 = what & 7;
        if (op1 == 3 && (op2 == 2 || op2 == 1)) {
            f.set_field(u64(op2 == 2 ? offsetof(state, dit) : offsetof(state, ssbs)), f.number(64, u64(what >> 3 & 1) << (op2 == 2 ? 24 : 12)));
            return outcome::translated;
        }
        f.trap(trap::undefined);                         // the others are not for a program
        return outcome::translated;
    }
    }
}

outcome lift_system(frame &f, const insn &i) {
    switch (i.layout) {
    case layout_exception:
        if (i.op == op_svc)
            f.system_call(u64(i.value));
        else
            f.trap(i.op == op_brk ? trap::breakpoint : trap::undefined, u64(i.value));
        return outcome::translated;
    case layout_hints:                                   // the signing ones with registers of their own too: integer.cpp
        if (i.op == op_xpaclri)
            f.set_x(30, f.without_signature(f.x(30)));
        return outcome::translated;
    case layout_barriers:
        switch (i.op) {
        case op_clrex: f.set_exclusive(f.number(64, 0)); break;
        case op_isb: f.barrier("isync"); break;
        case op_sb: f.barrier("isync"); break;           // nothing behind it begins before what is before it is done
        case op_dsb: f.barrier("sync"); break;
        default: {                                       // dmb: ld keeps loads before all, st stores before stores: lwsync does both
            const u32 kinds = u32(i.value) >> 3 & 3;
            f.barrier((kinds == 1 || kinds == 2) && f.opt.order != order::barrier_strict ? "lwsync" : "sync");
        }
        }
        return outcome::translated;
    case layout_pstate: return state_bit(f, i);
    case layout_systeminstrs: return instruction(f, i);
    case layout_systemmove: return move(f, i);
    default: return outcome::not_translated;
    }
}

}  // namespace p18::arm64
