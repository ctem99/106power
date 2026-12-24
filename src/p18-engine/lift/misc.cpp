// The family `misc` of instructions.tsv: what does nothing, hints, cpuid and the clock, the image of the x87 and SSE state,
// system calls, segment registers, and what only raises an exception. Pages: the Intel manual's PDF.
#include "lift.h"

namespace p18 {

using llvm::Value;

enum : u32 { debug_exception = 1, breakpoint = 3, overflow = 4, undefined_opcode = 6, protection = 13 };

// A program runs at a lower privilege than the gates of the interrupt table have, but for int3 and into (p. 1172-1174).
static void interrupt(frame &f, u32 vector) {
    if (vector == breakpoint || vector == overflow)
        f.trap(vector, 0, true);
    else
        f.trap(protection, vector * 8 + 2);
}

static void prefetch(frame &f, const insn &i, bool write) {
    llvm::IRBuilder<> &ir = f.ir;
    Value *at = ir.CreateIntToPtr(f.address(i.operands[0]), ir.getPtrTy());
    ir.CreateIntrinsic(ir.getVoidTy(), llvm::Intrinsic::prefetch, {at, ir.getInt32(write), ir.getInt32(3), ir.getInt32(1)});
}

// The time base into EDX:EAX (p. 1850). 32 bits written clear the upper half.
static void read_clock(frame &f) {
    Value *now = f.ir.CreateIntrinsic(f.ir.getInt64Ty(), llvm::Intrinsic::readcyclecounter, {});
    f.set_gpr(0, f.ir.CreateTrunc(now, f.ir.getInt32Ty()));
    f.set_gpr(2, f.ir.CreateTrunc(f.ir.CreateLShr(now, 32), f.ir.getInt32Ty()));
}

// fxsave and fxrstor: 512 bytes at a multiple of 16, else #GP (p. 1117, 1122)
static void image(frame &f, const insn &i, bool wide, bool load) {
    Value *at = f.address(i.operands[0]);
    f.trap_if(f.ir.CreateNot(f.test_aligned(at, 16)), protection);
    if (load)                                    // a reserved bit of MXCSR
        f.trap_if(f.ir.CreateICmpUGT(f.guest_load(f.ir.CreateAdd(at, f.number(64, 24)), 32), f.number(32, 0xFFFF)), protection);
    f.call_with_state(load ? "p18_fxrstor" : "p18_fxsave", f.ir.getVoidTy(),
                      {at, f.number(64, wide), f.number(64, f.opt.guest == mode_64 ? 16 : 8)}, load);
}

// AL := [RBX + AL] (p. 2871)
static void table_look_up(frame &f, const insn &i) {
    llvm::IRBuilder<> &ir = f.ir;
    Value *at = ir.CreateAdd(f.gpr(3), ir.CreateZExt(f.gpr(0, 8), ir.getInt64Ty()));
    if (i.address_size < 64)
        at = ir.CreateAnd(at, f.number(64, (u64{1} << i.address_size) - 1));
    if (i.segment == seg_fs || i.segment == seg_gs)
        at = ir.CreateAdd(at, f.field(i.segment == seg_fs ? offsetof(state, fs_base) : offsetof(state, gs_base), ir.getInt64Ty()));
    f.set_gpr(0, f.guest_load(at, 8));
}

static outcome move_segment(frame &f, const insn &i) {
    llvm::IRBuilder<> &ir = f.ir;
    const operand &to = i.operands[0], &from = i.operands[1];
    if (from.kind == segment_register) {         // into a register of more than 16 bits with zeros above it (p. 1317)
        Value *v = f.field(offsetof(state, selector) + 2 * from.reg, ir.getInt16Ty());
        f.write(to, to.size > 16 ? ir.CreateZExt(v, ir.getIntNTy(to.size)) : v);
        return outcome::translated;
    }
    if (to.kind != segment_register || (to.reg != seg_fs && to.reg != seg_gs))
        return outcome::not_translated;
    Value *v = ir.CreateZExt(f.read(from, 16), ir.getInt64Ty());
    f.call_with_state("p18_load_segment", ir.getVoidTy(), {f.number(64, to.reg), v}, true);
    return outcome::translated;
}

outcome lift_misc(frame &f, const insn &i) {
    llvm::IRBuilder<> &ir = f.ir;
    switch (i.op) {
    case op_nop:                                 // the address of the long forms is not used
    case op_endbr32:
    case op_endbr64:
        break;
    case op_pause:                               // "yield": the core's other threads get more of it (Power ISA 2.07B, or 27,27,27)
        ir.CreateCall(llvm::InlineAsm::get(llvm::FunctionType::get(ir.getVoidTy(), false), "or 27,27,27", "", true));
        break;
    case op_prefetchnta:
    case op_prefetcht0:
    case op_prefetcht1:
    case op_prefetcht2:
        prefetch(f, i, false);
        break;
    case op_prefetchw:
        prefetch(f, i, true);
        break;
    case op_clflush:                             // faults as a load does, on both (p. 848; Power ISA 2.07B, dcbf)
        f.access("1:\tdcbf 0,$0", "r", "", ir.getVoidTy(), {f.address(i.operands[0])});
        break;
    case op_xlatb:
        table_look_up(f, i);
        break;
    case op_cpuid:
        f.call_with_state("p18_cpuid", ir.getVoidTy(), {}, true);
        break;
    case op_rdtsc:
        read_clock(f);
        break;
    case op_rdtscp: {                            // after all before it, loads too; ECX is IA32_TSC_AUX (p. 1848)
        Value *thread = f.call_with_state("p18_thread_number", ir.getInt64Ty(), {}, false);
        ir.CreateCall(llvm::InlineAsm::get(llvm::FunctionType::get(ir.getVoidTy(), false), "sync\n\tisync", "~{memory}", true));
        read_clock(f);
        f.set_gpr(1, ir.CreateTrunc(thread, ir.getInt32Ty()));
        break;
    }
    case op_fxsave:
    case op_fxsave64:
        image(f, i, i.op == op_fxsave64, false);
        break;
    case op_fxrstor:
    case op_fxrstor64:
        image(f, i, i.op == op_fxrstor64, true);
        break;
    case op_mov:
        return move_segment(f, i);
    case op_syscall:                             // p. 1988: in 64-bit mode only
        if (f.opt.guest != mode_64) {
            f.trap(undefined_opcode);
            break;
        }
        f.set_gpr(11, f.eflags());
        f.set_gpr(1, f.number(64, f.next));
        f.leave(f.call_with_state("p18_syscall", ir.getInt64Ty(), {}, true));
        break;
    case op_int3:
        interrupt(f, breakpoint);
        break;
    case op_int:
        interrupt(f, u32(i.operands[0].value) & 0xFF);
        break;
    case op_int1:                                // the privilege of the gate does not matter to this one (p. 1172)
        f.trap(debug_exception, 0, true);
        break;
    case op_ud2:
        f.trap(undefined_opcode);
        break;
    case op_rdpmc:                               // no counter is presented (cpuid leaf 0AH), so every number is a wrong one, p. 1840
    case op_hlt:                                 // at privilege 0 only
    case op_cli:                                 // IOPL is 0
    case op_sti:
    case op_in:
    case op_out:
        f.trap(protection);
        break;
    default: return outcome::not_translated;
    }
    return outcome::translated;
}

}  // namespace p18
