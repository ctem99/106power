// The family `branches` of forms.tsv: jumps, calls and returns, and the jump tables compilers make.
//
// A jump within reach of the frame stays in the region; so do the targets of a jump table, as far as they are found. A call is a
// host call, frame::call_region. A return, and a jump to an address that nobody knew, leave the region with the address. The forms
// that prove a pointer's signature first are the plain ones (integer.cpp).
#include "frame.h"

namespace p18::arm64 {

using llvm::Value;

// Jump tables: numbers of 1, 2 or 4 bytes, mostly divided by 4, that are added to the table's address or another place's. The index
// is held against a constant before, or cut by an `and`. What is found is a guess that only says which addresses are worth a case of
// the switch: the address itself is always read and added up by the instructions, and one that no case has leaves the region.

constexpr u32 steps = 32, far_steps = 512, most_entries = 1024;

struct place {               // an instruction on the way here, seen from the one after it
    u64 at;
    insn i;
};

static bool step_back(const frame &f, place &p) { return f.before(p.at, &p.at, &p.i); }

static bool writes(const insn &i, u32 r) {
    if (i.op == op_bl || i.op == op_blr)
        return r < 19;                                    // those a function may change
    if (i.index != index_offset && i.rn == r)
        return true;
    if (i.op == op_load_pair && i.ra == r)
        return true;
    if (i.op == op_store_exclusive || i.op == op_store_exclusive_pair || i.op == op_cas || i.op == op_casp)
        return i.rm == r || (i.op == op_casp && i.rm + 1u == r);
    return i.op != op_store && i.op != op_store_pair && i.op != op_prfm && i.family != family_branches && i.family != family_system && !i.vector && i.rd == r;
}

static bool definition(const frame &f, u32 r, place &p, u32 most = steps) {
    for (u32 n = 0; n < most && step_back(f, p); n++)
        if (writes(p.i, r))
            return true;
    return false;
}

// The value of a register before `p`, when it was set to an address of the program.
static bool constant(const frame &f, u32 r, place p, u64 *value) {
    if (!definition(f, r, p, far_steps))                  // it may be set before a loop
        return false;
    switch (p.i.layout) {
    case layout_pcreladdr: *value = (p.i.op == op_adrp ? p.at & -4096ull : p.at) + u64(p.i.value); return true;
    case layout_addsub_imm:
        if (p.i.op != op_add || p.i.size != 64 || !constant(f, p.i.rn, p, value))
            return false;
        *value += u64(p.i.value);
        return true;
    case layout_log_shift: return p.i.op == op_orr && p.i.rn == zero && !p.i.amount && p.i.size == 64 && constant(f, p.i.rm, p, value);
    default: return false;
    }
}

// How many values an index register can have before `p`, 0 when nothing says it.
static u64 bound(const frame &f, u32 r, place p) {
    s64 above = -1;                                       // what a comparison with n adds to n, once its jump was seen
    for (u32 n = 0; n < steps; n++) {
        const u64 after = p.at;
        if (!step_back(f, p))
            return 0;
        const insn &i = p.i;
        if (i.op == op_b_cond) {
            const u32 held = after == p.at + 4 ? i.condition ^ 1u : i.condition;      // on the way here
            above = held == 3 ? 0 : held == 9 ? 1 : -1;   // lo; ls
        } else if (i.op == op_subs && i.layout == layout_addsub_imm && i.rn == r && i.rd == zero && above >= 0) {
            return u64(i.value) + u64(above);
        } else if (writes(i, r)) {
            if (i.op == op_and && i.layout == layout_log_imm)
                return u64(i.value) + 1;
            if (i.op == op_ubfm && i.value >= i.amount && i.value - i.amount < 10)
                return u64{1} << (i.value - i.amount + 1);
            if (i.op == op_subs && i.layout == layout_addsub_imm && above >= 0)       // the jump asked whether it went below 0
                return 0;
            if (i.op != op_orr || i.rn != zero || i.amount || i.layout != layout_log_shift)
                return 0;
            r = i.rm;                                     // a copy
        }
    }
    return 0;
}

static std::vector<u64> jump_table(const frame &f, const insn &i) {
    place sum{f.pc, i}, load;
    std::vector<u64> all;
    u64 base, table;
    if (!definition(f, i.rn, sum) || sum.i.op != op_add || sum.i.layout == layout_addsub_imm || !constant(f, sum.i.rn, sum, &base))
        return all;
    load = sum;
    if (!definition(f, sum.i.rm, load) || load.i.op != op_load || load.i.layout != layout_ldst_regoff || !constant(f, load.i.rn, load, &table))
        return all;
    const u32 size = load.i.bits / 8;
    if (1u << load.i.amount != size)
        return all;
    const bool sign = load.i.sign || (sum.i.extend != no_extension && sum.i.extend & 4);
    const u64 count = std::min<u64>(bound(f, load.i.rm, load), most_entries);
    for (u64 k = 0; k < count; k++) {
        const u8 *bytes = f.guest_bytes(table + k * size, size);
        if (!bytes)
            break;
        u64 v = 0;
        for (u32 b = 0; b < size; b++)
            v |= u64{bytes[b]} << 8 * b;
        if (sign && v >> (8 * size - 1))
            v |= ~u64{0} << 8 * size;
        const u64 to = base + (v << sum.i.amount);
        if (f.holds_code(to) && !(to & 3) && std::find(all.begin(), all.end(), to) == all.end())
            all.push_back(to);
    }
    return all;
}

outcome lift_branches(frame &f, const insn &i) {
    const u64 to = f.pc + u64(i.value);
    switch (i.op) {
    case op_b: f.jump(to); break;
    case op_b_cond:
        if (i.condition >= 14)
            f.jump(to);
        else
            f.branch(f.condition(i.condition), to);
        break;
    case op_cbz:
    case op_cbnz: {
        Value *v = f.x(i.rd, i.size), *none = f.number(i.size, 0);
        f.branch(i.op == op_cbz ? f.ir.CreateICmpEQ(v, none) : f.ir.CreateICmpNE(v, none), to);
        break;
    }
    case op_tbz:
    case op_tbnz: {
        Value *bit = f.ir.CreateAnd(f.x(i.rd), f.number(64, u64{1} << i.amount)), *none = f.number(64, 0);
        f.branch(i.op == op_tbz ? f.ir.CreateICmpEQ(bit, none) : f.ir.CreateICmpNE(bit, none), to);
        break;
    }
    case op_bl:
        f.set_x(30, f.number(64, f.next));
        if (to == f.next)                                 // only to learn the address: nothing returns from it
            f.jump(to);
        else
            f.call_region(f.number(64, to));
        break;
    case op_blr:
    case op_blraa:
    case op_blraaz:
    case op_blrab:
    case op_blrabz: {
        Value *there = f.x(i.rn);
        f.set_x(30, f.number(64, f.next));
        f.call_region(there);
        break;
    }
    case op_br:
    case op_braa:
    case op_braaz:
    case op_brab:
    case op_brabz: f.jump(f.x(i.rn), f.known_targets(jump_table(f, i))); break;
    case op_ret: f.leave(f.x(i.rn)); break;
    case op_retaa:
    case op_retab: f.leave(f.x(30)); break;
    default: return outcome::not_translated;
    }
    return outcome::translated;
}

}  // namespace p18::arm64
