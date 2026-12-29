// Runs: instructions that look at FPCR one after another, with what lies between them, translated twice. The program takes the quick
// translation in the ordinary mode (exact.h) and the careful one in every other. FPCR does not change in a run, so one test is enough
// for all of it; both ways meet behind its last instruction. In the ordinary mode every operation of POWER8 raises the flags
// Arm's raises, so nothing has to be put back, and a run goes over accesses; what an operation of the quick translation may have
// wrong, one NaN for another, is looked at right behind it.
#include <llvm/IR/MDBuilder.h>
#include <llvm/Support/ErrorHandling.h>

#include "frame.h"

namespace p18::arm64 {

// It has one way on, comes to no routine that may write FPCR, and is certain to be translated.
bool frame::may_lie_in(const insn &i) const {
    switch (i.family) {
    case family_integer: case family_loads: case family_structures: case family_floats: case family_vectors:
        return i.exception == none && opt.lifted >> i.family & 1;
    default: return false;
    }
}

void frame::run() {
    enum : u32 { longest = 96, widest_gap = 8 };
    const u64 first = pc;
    u64 last = first;
    for (u32 count = 1, gap = 0; count < longest && gap <= widest_gap; count++) {
        const u64 at = first + 4 * count;
        if (!holds_code(at) || blocks.count(at) || (opt.cut && opt.cut(at)))
            break;
        read_instruction(at);
        if (!may_lie_in(instruction))
            break;
        gap++;
        if (by_mode(instruction))
            last = at, gap = 0;
    }

    llvm::BasicBlock *quick = new_block(), *slow = new_block(), *end = new_block();
    ir.CreateCondBr(ir.CreateLoad(ir.getInt1Ty(), ordinary), quick, slow, llvm::MDBuilder(ir.getContext()).createLikelyBranchWeights());
    const std::array<fact, 32> before = facts;
    std::array<fact, 32> after;
    for (bool which : {false, true}) {
        careful = which;
        ir.SetInsertPoint(careful ? slow : quick);
        after = facts;
        facts = before;
        for (u64 at = first;; at = next) {
            pc = at;
            read_instruction(at);
            code_pages.insert(at & -4096ull);
            const insn i = instruction;
            if (!lift_one(i) || ended)
                llvm::report_fatal_error("an instruction of a run is not translated");
            if (at == last)
                break;
            came_from.emplace(next, pc);
        }
        ir.CreateBr(end);
    }
    careful = false;
    ir.SetInsertPoint(end);
    for (u32 n = 0; n < 32; n++)                         // the values were made on one of the ways
        facts[n] = {facts[n].quiet & after[n].quiet, nullptr};
}

}  // namespace p18::arm64
