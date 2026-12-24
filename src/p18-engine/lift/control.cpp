// The family `control` of instructions.tsv: jumps, calls, returns, loops and the frame of a function.
//
// A jump within reach of the frame stays in the region; so do the targets of a jump table, as far as they are found. A call
// is a host call, frame::call_region. A return, and a jump to an address that nobody knew, leave the region with the address.
#include "lift.h"

namespace p18 {

using llvm::Value;

// Where a direct jump or call goes.
static u64 target(const frame &f, const insn &i) {
    u64 at = f.next + u64(i.operands[0].value);
    return i.size == 64 ? at : at & ((u64{1} << i.size) - 1);
}

// Jump tables. There are two kinds: 8-byte addresses, and 4-byte distances from the table, or from another place, that are
// added to it. The index is held against a constant before, or cut by an `and`; where nothing says how far it goes, as
// in the C library's string functions, the table ends where the program's code has another address, or at an entry that is
// no code. Those functions also jump into rows of blocks of one size, a power of 2. What is found here is a guess that
// only says which addresses are worth a case of the switch: the address itself is always read and added up by the
// instructions, and one that no case has leaves the region. So it does no harm that not every write of a register is seen,
// nor that the program may come here another way.

constexpr u32 steps = 32, far_steps = 512, most_entries = 1024;

struct place {               // an instruction on the way here, seen from the one after it
    u64 at;
    insn i;
};

static bool step_back(const frame &f, place &p) { return f.before(p.at, &p.at, &p.i); }

static bool writes(const insn &i, u32 reg) {
    if (i.op == op_cmp || i.op == op_test || i.op == op_push || i.op == op_bt)
        return false;
    return i.count && i.operands[0].kind == gpr && i.operands[0].reg == reg;
}

// Goes back from `p` to the instruction that wrote a register.
static bool definition(const frame &f, u32 reg, place &p, u32 most = steps) {
    for (u32 n = 0; n < most && step_back(f, p); n++)
        if (writes(p.i, reg))
            return true;
    return false;
}

// The value of a register before `p`, when it was set to an address of the program.
static bool constant(const frame &f, u32 reg, place p, u64 *value) {
    if (!definition(f, reg, p, far_steps) || p.i.count < 2)      // it may be set before a loop
        return false;
    const operand &from = p.i.operands[1];
    if (p.i.op == op_mov && from.kind == immediate)
        *value = u64(from.value);
    else if (p.i.op == op_lea && from.index == no_register && (from.reg == base_rip || from.reg == no_register))
        *value = u64(from.value) + (from.reg == base_rip ? p.at + p.i.length : 0);
    else
        return false;
    return true;
}

// How many values an index register can have before `p`, 0 when nothing says it.
static u64 bound(const frame &f, u32 reg, place p) {
    s64 above = -1;                                       // what a comparison with n adds to n, once its jump was seen
    for (u32 n = 0; n < steps; n++) {
        u64 after = p.at;
        if (!step_back(f, p))
            return 0;
        const operand &to = p.i.operands[0], &from = p.i.operands[1];
        if (p.i.op >= op_jo && p.i.op <= op_jg) {
            u32 condition = p.i.op - op_jo;               // that held on the way here
            if (after == p.at + p.i.length)
                condition ^= 1;
            above = condition == 2 ? 0 : condition == 6 ? 1 : -1;       // below; below or equal
        } else if (p.i.op == op_cmp && to.kind == gpr && to.reg == reg && from.kind == immediate && above >= 0) {
            return u64(from.value) + u64(above);
        } else if (writes(p.i, reg)) {
            if (p.i.op == op_and && from.kind == immediate)
                return u64(from.value) + 1;
            if ((p.i.op != op_mov && p.i.op != op_movzx && p.i.op != op_movsxd) || from.kind != gpr)
                return 0;
            reg = from.reg;                               // a copy
        }
    }
    return 0;
}

static u64 little(const u8 *bytes, u32 count) {
    u64 v = 0;
    for (u32 k = 0; k < count; k++)
        v |= u64{bytes[k]} << 8 * k;
    return v;
}

// The entries of the table that `from`, read by the instruction at `p`, is an entry of; `added` to each.
static std::vector<u64> entries(const frame &f, const operand &from, const place &p, u64 added) {
    std::vector<u64> all;
    u32 size = from.size / 8;
    u64 table = u64(from.value), base = 0;
    if (from.kind != memory || from.index == no_register || from.scale != size || (from.reg < base_rip && !constant(f, from.reg, p, &base)))
        return all;
    table += from.reg == base_rip ? p.at + p.i.length : base;
    u64 count = bound(f, from.index, p);
    const bool bounded = count != 0;
    if (!bounded && f.opt.places) {
        auto end = f.opt.places->upper_bound(table);
        count = end == f.opt.places->end() ? most_entries : (*end - table) / size;
    }
    for (u64 k = 0; k < std::min<u64>(count, most_entries); k++) {
        const u8 *bytes = f.guest_bytes(table + k * size, size);
        if (!bytes)
            break;
        u64 v = little(bytes, size), to = added + (size == 4 ? u64(s64(int(u32(v)))) : v);
        if (!f.holds_code(to)) {
            if (!bounded)
                break;
        } else if (std::find(all.begin(), all.end(), to) == all.end()) {
            all.push_back(to);
        }
    }
    return all;
}

// The blocks of 2^shift bytes from `first` on that an index, shifted by the instruction at `p`, chooses from.
static std::vector<u64> blocks(const frame &f, u32 index, const place &p, u64 first, u64 shift) {
    std::vector<u64> all;
    const u64 count = std::min<u64>(bound(f, index, p), most_entries);
    for (u64 k = 0; k < count && f.holds_code(first + (k << shift)); k++)
        all.push_back(first + (k << shift));
    return all;
}

static std::vector<u64> jump_table(const frame &f, const insn &i) {
    place p{f.pc, i};
    operand to = i.operands[0];
    if (to.kind == memory)
        return entries(f, to, p, 0);
    if (!definition(f, to.reg, p) || p.i.count < 2)
        return {};
    operand from = p.i.operands[1];
    if (p.i.op == op_mov && from.size == f.opt.guest)
        return entries(f, from, p, 0);
    std::pair<u32, u32> sum;
    if (p.i.op == op_add && from.kind == gpr)
        sum = {to.reg, from.reg};
    else if (p.i.op == op_lea && from.reg < base_rip && from.index != no_register && from.scale == 1 && !from.value)
        sum = {from.reg, from.index};
    else
        return {};
    for (auto [distance, base] : {sum, {sum.second, sum.first}}) {
        place q = p;
        u64 added;
        if (!constant(f, base, p, &added) || !definition(f, distance, q) || q.i.count < 2)
            continue;
        const operand &what = q.i.operands[1];
        if ((q.i.op == op_movsxd || q.i.op == op_mov) && what.size == 32)
            return entries(f, what, q, added);
        if (q.i.op == op_shl && what.kind == immediate && what.value >= 3 && what.value < 12)
            return blocks(f, distance, q, added, u64(what.value));
    }
    return {};
}

static outcome jump(frame &f, const insn &i) {
    if (i.operands[0].kind == relative) {
        f.jump(target(f, i));
        return outcome::translated;
    }
    std::vector<u64> known = jump_table(f, i);
    if (f.opt.tables) {
        auto [found, first] = f.opt.tables->try_emplace(f.pc);
        std::vector<u64> &most = found->second;
        if (known.size() > most.size()) {
            for (u64 to : known)                          // a region made before has no case for them all
                if (!first)
                    f.opt.region(to);
            most = known;
        }
        known = most;
    }
    f.jump(f.ir.CreateZExt(f.read(i.operands[0]), f.ir.getInt64Ty()), known);
    return outcome::translated;
}

static outcome call(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    bool direct = to.kind == relative;
    Value *there = direct ? f.number(64, target(f, i)) : f.ir.CreateZExt(f.read(to), f.ir.getInt64Ty());
    Value *sp = f.sp(), *pushed = f.moved_sp(sp, -(i.size / 8));
    f.guest_store(pushed, f.number(i.size, f.next));
    f.set_sp(pushed);
    if (direct && target(f, i) == f.next)                 // only to learn the address: nothing returns from it
        f.jump(f.next);
    else
        f.call_region(there, sp);
    return outcome::translated;
}

static outcome give_back(frame &f, const insn &i) {
    Value *sp = f.sp(), *there = f.guest_load(sp, i.size);
    f.set_sp(f.moved_sp(sp, i.size / 8 + (i.count ? i.operands[0].value : 0)));
    f.leave(f.ir.CreateZExt(there, f.ir.getInt64Ty()));
    return outcome::translated;
}

static outcome count_down(frame &f, const insn &i) {
    Value *count = f.ir.CreateSub(f.gpr(1, i.address_size), f.number(i.address_size, 1));
    Value *taken = f.ir.CreateICmpNE(count, f.number(i.address_size, 0));
    if (i.op != op_loop)
        taken = f.ir.CreateAnd(taken, f.condition(i.op == op_loope ? 4 : 5));
    f.set_gpr(1, count);
    f.branch(taken, target(f, i));
    return outcome::translated;
}

static outcome enter(frame &f, const insn &i) {
    s64 size = i.size / 8, room = i.operands[0].value & 0xFFFF;
    u32 level = i.operands[1].value & 31;
    Value *link = f.opt.guest == mode_32 ? f.ir.CreateZExt(f.gpr(5, 32), f.ir.getInt64Ty()) : f.gpr(5);
    Value *sp = f.moved_sp(f.sp(), -size), *here = f.ir.CreateTrunc(sp, f.ir.getIntNTy(i.size));
    f.guest_store(sp, f.gpr(5, i.size));
    for (u32 n = 1; n < level; n++) {                     // the outer functions' frames
        link = f.moved_sp(link, -size);
        sp = f.moved_sp(sp, -size);
        f.guest_store(sp, f.guest_load(link, i.size));
    }
    if (level) {
        sp = f.moved_sp(sp, -size);
        f.guest_store(sp, here);
    }
    if (room) {                                           // faults when the new top cannot be written (SDM p. 999); changes nothing
        sp = f.moved_sp(sp, -room);
        f.access("1:\tlbarx $0,0,$1\n2:\tstbcx. $0,0,$1\n\tbne- 1b", "=&r,r", "~{cr0}", f.ir.getInt64Ty(), {sp}, 2);
    }
    f.set_gpr(5, here);
    f.set_sp(sp);
    return outcome::translated;
}

static outcome leave_frame(frame &f, const insn &i) {
    Value *sp = f.opt.guest == mode_32 ? f.ir.CreateZExt(f.gpr(5, 32), f.ir.getInt64Ty()) : f.gpr(5);
    Value *link = f.guest_load(sp, i.size);
    f.set_gpr(5, link);
    f.set_sp(f.moved_sp(sp, i.size / 8));
    return outcome::translated;
}

outcome lift_control(frame &f, const insn &i) {
    if (i.op >= op_jo && i.op <= op_jg) {
        f.branch(f.condition(i.op - op_jo), target(f, i));
        return outcome::translated;
    }
    switch (i.op) {
    case op_jmp: return jump(f, i);
    case op_call: return call(f, i);
    case op_ret: return give_back(f, i);
    case op_loop:
    case op_loope:
    case op_loopne: return count_down(f, i);
    case op_jcxz:
    case op_jecxz:
    case op_jrcxz:
        f.branch(f.ir.CreateICmpEQ(f.gpr(1, i.address_size), f.number(i.address_size, 0)), target(f, i));
        return outcome::translated;
    case op_enter: return enter(f, i);
    case op_leave: return leave_frame(f, i);
    default: return outcome::not_translated;              // bound and into, of 32-bit mode
    }
}

}  // namespace p18
