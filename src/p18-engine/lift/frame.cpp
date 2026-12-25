// The frame of the translator: makes a region out of guest code, keeps guest registers and flags as values, and writes
// the fault map. lift.h says what a family sees of it; memory.cpp has the accesses.
//
// While IR is written, each guest register and each part of the flag record is a stack slot, read from the state block at
// the region's entry; LLVM turns the slots into values. finish() then looks, along all paths, which slots may have
// changed since the state block was last written, and
//   - at a boundary stores those,
//   - at a guest access names them as operands of its assembly, which writes the registers they are in into the map.
#include "lift.h"

#include "chain.h"
#include "routines/sse_fp.h"

#include <llvm/IR/CFG.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/Support/ErrorHandling.h>

namespace p18 {

using llvm::Value;

using lift_function = outcome (*)(frame &, const insn &);
static const lift_function lifts[] = {
#define FAMILY(name) lift_##name,
#include "families.inc"
#undef FAMILY
};

// slots and the state block

u64 frame::slot_offset(u32 n) {
    if (n >= slot_xmm)
        return offsetof(state, xmm) + 16 * (n - slot_xmm);
    if (n >= slot_flags)
        return offsetof(state, flag_kind) + 8 * (n - slot_flags);
    return offsetof(state, gpr) + 8 * n;
}
static_assert(offsetof(state, other_flags) == offsetof(state, flag_kind) + 4 * 8);

Value *frame::field(Value *at, llvm::Type *type) {
    return ir.CreateAlignedLoad(type, ir.CreateInBoundsGEP(ir.getInt8Ty(), block_of_state, at), llvm::Align(8));
}

void frame::set_field(Value *at, Value *v) {
    ir.CreateAlignedStore(v, ir.CreateInBoundsGEP(ir.getInt8Ty(), block_of_state, at), llvm::Align(8));
}

Value *frame::field(u64 at, llvm::Type *type) { return field(number(64, at), type); }
void frame::set_field(u64 at, Value *v) { set_field(number(64, at), v); }

// Between an XMM register and the block, which has its low half first on either host.
Value *frame::halves(Value *v) {
    return ir.CreateShuffleVector(v, llvm::ArrayRef<int>{int(lane(64, 0)), int(lane(64, 1))});
}

Value *frame::slot_from_state(u32 n) {
    if (n < slot_xmm)
        return field(slot_offset(n), ir.getInt64Ty());
    Value *v = field(slot_offset(n), xmm_type);
    return halves(v);
}

void frame::slot_to_state(u32 n) {
    Value *v = ir.CreateLoad(slot[n]->getAllocatedType(), slot[n]);
    set_field(slot_offset(n), n < slot_xmm ? v : halves(v));
}

void frame::fill() {
    for (u32 n = 0; n < slots; n++)
        if (slot[n])
            ir.CreateStore(slot_from_state(n), slot[n]);
    Value *word[4];
    for (u32 n = 0; n < 4; n++)
        word[n] = ir.CreateLoad(ir.getInt64Ty(), slot[slot_flags + n]);
    spread_flags(call("p18_flags", ir.getInt64Ty(), word));
    look_at_mode();
    reloads.push_back(ir.CreateCall(reload_mark));
}

void frame::look_at_mode() {
    Value *mode = ir.CreateAnd(field(offsetof(state, mxcsr), ir.getInt64Ty()), number(64, mxcsr_mode));
    ir.CreateStore(ir.CreateICmpEQ(mode, number(64, mxcsr_ordinary)), ordinary);
}

outcome frame::lift_one(const insn &i) {
    if (opt.first && opt.first(*this, i) == outcome::translated)
        return outcome::translated;
    return opt.lifted >> i.family & 1 ? lifts[i.family](*this, i) : outcome::not_translated;
}

frame::frame(llvm::Module &m, const options &o, const std::string &name, const code &c, u64 entry)
    : ir(m.getContext()), opt(o), module(m), source(c), xmm_type(llvm::FixedVectorType::get(ir.getInt64Ty(), 2)) {
    llvm::FunctionType *type = llvm::FunctionType::get(ir.getInt64Ty(), {ir.getPtrTy()}, false);
    function = llvm::cast<llvm::Function>(m.getOrInsertFunction(name, type).getCallee());       // a call may have named it
    if (!function->empty())
        llvm::report_fatal_error("two regions of one name");
    // weak: LLVM draws nothing from its body for a region that calls it, since it can be dropped and replaced at run time
    function->setLinkage(llvm::Function::WeakAnyLinkage);
    function->addFnAttr(llvm::Attribute::NoUnwind);
    block_of_state = function->getArg(0);            // not noalias: a fault reads the block in the middle of an access
    llvm::FunctionType *mark = llvm::FunctionType::get(ir.getVoidTy(), false);
    boundary_mark = m.getOrInsertFunction("p18.boundary", mark);
    reload_mark = m.getOrInsertFunction("p18.reload", mark);
    settle_mark = m.getOrInsertFunction("p18.settle", mark);

    ir.SetInsertPoint(new_block());
    for (u32 n = 0; n < slots; n++)
        if (n < slot_flags + 5 || n >= slot_xmm)
            slot[n] = ir.CreateAlloca(n < slot_xmm ? ir.getInt64Ty() : xmm_type);
    for (llvm::AllocaInst *&f : one_flag)
        f = ir.CreateAlloca(ir.getInt1Ty());
    for (llvm::AllocaInst **f : {&less, &less_equal, &below_equal, &ordinary})
        *f = ir.CreateAlloca(ir.getInt1Ty());
    poll_page = field(offsetof(state, poll_page), ir.getPtrTy());
    fill();
    ir.CreateBr(block(entry));

    while (!waiting.empty()) {
        u64 at = waiting.back();
        waiting.pop_back();
        ir.SetInsertPoint(blocks[at]);
        for (ended = false; !ended;) {
            if (!holds_code(at) || (at != entry && opt.cut && opt.cut(at))) {
                leave(number(64, at));
                break;
            }
            insn i;
            decode(source.bytes + (at - source.address), u32(source.length - (at - source.address)), opt.guest, &i);
            pc = at;
            next = at + i.length;
            for (u64 page = at & -4096ull; page < next || page <= at; page += 4096)
                code_pages.insert(page);
            address_bits = i.address_size;
            if (i.exception == invalid_opcode || i.exception == general_protection) {
                trap(i.exception == invalid_opcode ? 6 : 13);
                break;
            }
            llvm::BasicBlock *before = ir.GetInsertBlock();
            size_t written = before->size();
            bool done = i.exception == none && (chain::lift(*this, i) || lift_one(i) == outcome::translated);
            if (!done) {
                if (ir.GetInsertBlock() != before || before->size() != written || ended)
                    llvm::report_fatal_error("a family wrote IR for an instruction it does not translate");
                untranslated.emplace_back(at, i.exception == none ? u32{i.family} : u32{families});
                set_field(offsetof(state, rip), number(64, pc));
                boundary();
                ir.CreateRet(ir.CreateCall(module.getOrInsertFunction("p18_untranslated", type), {block_of_state}));
                break;
            }
            at = next;
            if (!ended)
                came_from.emplace(next, pc);
            if (!ended && blocks.count(at)) {
                ir.CreateBr(blocks[at]);
                break;
            }
        }
    }
    if (!opt.only_search)
        finish();
}

// The block that begins at a guest address; made and put on the list when there is none. A jump into the middle of an
// instruction or of a block gets a block of its own, so nothing is ever cut in two.
llvm::BasicBlock *frame::block(u64 at) {
    llvm::BasicBlock *&b = blocks[at];
    if (!b) {
        b = new_block();
        waiting.push_back(at);
        if (blocks.size() > 1)                           // all but the entry
            came_from.emplace(at, pc);
    }
    return b;
}

bool frame::holds_code(u64 at) const { return at - source.address < source.length && at >= source.first && at < source.end; }

const u8 *frame::guest_bytes(u64 at, u64 count) const {
    u64 offset = at - source.address;
    return offset <= source.length && count <= source.length - offset ? source.bytes + offset : nullptr;
}

bool frame::before(u64 at, u64 *from, insn *i) const {
    auto found = came_from.find(at);
    if (found == came_from.end())
        return false;
    *from = found->second;
    decode(guest_bytes(*from, 1), u32(source.length - (*from - source.address)), opt.guest, i);
    return true;
}

void frame::settle(u32 writes) { settles[ir.CreateCall(settle_mark)] = writes; }

// The slots whose values somebody asks for from the start of each block on. One that is written on all ways before it is read,
// before an access, which would show it if it faulted, and before the state block is written, is not asked for: a poll need not
// store it, and LLVM need not make a value in each turn of a loop that x86's instructions leave behind and nobody uses.
std::map<const llvm::BasicBlock *, frame::asked> frame::asked_later() {
    std::map<const Value *, u32> number_of;
    for (u32 n = 0; n < slots; n++)
        if (slot[n])
            number_of[slot[n]] = n;
    for (u32 n = 0; n < 6; n++)
        number_of[one_flag[n]] = slots + n;
    number_of[less] = slots + 6, number_of[less_equal] = slots + 7, number_of[below_equal] = slots + 8;
    std::set<const Value *> guest;
    for (const pending_access &a : accesses)
        guest.insert(a.call);
    std::map<const llvm::BasicBlock *, asked> at_start;
    for (bool again = true; again;) {
        again = false;
        for (const llvm::BasicBlock &b : llvm::reverse(*function)) {
            asked now;
            if (auto on = stopped.find(&b); on != stopped.end()) {
                now = at_start[on->second];
            } else {
                for (const llvm::BasicBlock *s : llvm::successors(&b))
                    now |= at_start[s];
                for (const llvm::Instruction &i : llvm::reverse(b)) {
                    if (const auto *s = llvm::dyn_cast<llvm::StoreInst>(&i)) {
                        if (auto n = number_of.find(s->getPointerOperand()); n != number_of.end()) {
                            now.reset(n->second);
                            for (u32 k = 1; n->second == slot_flags && k < 4; k++)       // set_record: the others are its own, or not looked at
                                now.reset(slot_flags + k);
                        }
                    } else if (const auto *l = llvm::dyn_cast<llvm::LoadInst>(&i)) {
                        if (auto n = number_of.find(l->getPointerOperand()); n != number_of.end())
                            now.set(n->second);
                    } else if (const auto *c = llvm::dyn_cast<llvm::CallInst>(&i)) {
                        if (guest.count(c) || c->getCalledOperand() == boundary_mark.getCallee() || c->getCalledOperand() == settle_mark.getCallee())
                            now.set();
                    }
                }
            }
            if (now != at_start[&b])
                at_start[&b] = now, again = true;
        }
    }
    for (auto &[b, now] : at_start) {                    // the flags' four belong together
        bool of_flags = false;
        for (u32 n = 0; n < now.size(); n++)
            of_flags |= now[n] && (n >= slots || (n >= slot_flags && n < slot_flags + 4));
        for (u32 n = slot_flags; n < slot_flags + 4; n++)
            now[n] = of_flags;
    }
    return at_start;
}

void frame::finish() {
    put_barriers();
    using set = std::bitset<slots>;
    std::map<const Value *, u32> number_of;
    for (u32 n = 0; n < slots; n++)
        if (slot[n])
            number_of[slot[n]] = n;
    std::map<const llvm::Instruction *, const pending_access *> access_of;
    for (const pending_access &a : accesses)
        access_of[a.call] = &a;
    auto is_mark = [&](const llvm::Instruction &i) {
        const auto *c = llvm::dyn_cast<llvm::CallInst>(&i);
        return c && (c->getCalledOperand() == boundary_mark.getCallee() || c->getCalledOperand() == reload_mark.getCallee());
    };
    std::map<const llvm::Instruction *, set> settled;    // what a call of settle_mark puts into the block, if it has changed
    auto step = [&](const llvm::Instruction &i, set &changed) {
        if (const auto *s = llvm::dyn_cast<llvm::StoreInst>(&i)) {
            if (auto n = number_of.find(s->getPointerOperand()); n != number_of.end())
                changed.set(n->second);
        } else if (is_mark(i)) {
            changed.reset();
        } else if (auto s = settled.find(&i); s != settled.end()) {
            changed &= ~s->second;
        }
    };
    const std::map<const llvm::BasicBlock *, asked> asked_from = asked_later();
    std::map<const llvm::BasicBlock *, set> at_start;
    auto look = [&] {
        for (bool again = true; again;) {
            again = false;
            for (llvm::BasicBlock &b : *function) {
                set changed = at_start[&b];
                for (const llvm::Instruction &i : b)
                    step(i, changed);
                for (const llvm::BasicBlock *s : llvm::successors(&b)) {
                    set joined = at_start[s] | changed;
                    if (joined != at_start[s])
                        at_start[s] = joined, again = true;
                }
            }
        }
    };
    look();
    if (!settles.empty()) {                              // once more, since what they put away has not changed behind them
        for (llvm::BasicBlock &b : *function) {
            set changed = at_start[&b];
            for (const llvm::Instruction &i : b) {
                if (auto s = settles.find(&i); s != settles.end()) {
                    const set in_loop = changed | set(s->second);
                    for (u32 n = 0, numbers = 0; n < slot_xmm; n++)
                        if (in_loop[n] && numbers++ >= mapped_numbers)
                            settled[&i].set(n);
                }
                step(i, changed);
            }
        }
        at_start.clear();
        look();
    }

    for (llvm::BasicBlock &b : *function) {
        set changed = at_start[&b];
        for (llvm::Instruction &i : llvm::make_early_inc_range(b)) {
            auto found = access_of.find(&i);
            if (found == access_of.end()) {
                if (is_mark(i) && llvm::cast<llvm::CallInst>(i).getCalledOperand() == boundary_mark.getCallee()) {
                    ir.SetInsertPoint(&i);
                    for (u32 n = 0; n < slots; n++)
                        if (changed[n] && (!stopped.count(&b) || asked_from.at(&b)[n]))
                            slot_to_state(n);
                } else if (auto s = settled.find(&i); s != settled.end()) {
                    ir.SetInsertPoint(&i);
                    for (u32 n = 0; n < slot_xmm; n++)
                        if (changed[n] && s->second[n])
                            slot_to_state(n);
                }
                step(i, changed);
                continue;
            }
            const pending_access &a = *found->second;
            ir.SetInsertPoint(&i);
            std::vector<Value *> operands(a.call->arg_begin(), a.call->arg_end());
            std::string constraints = a.constraints, text = a.text;
            u32 next_operand = constraints.empty() ? 0 : 1 + u32(std::count(constraints.begin(), constraints.end(), ',')), numbers = 0;
            std::vector<std::pair<u32, std::string>> registers;
            for (u32 n = 0; n < slots; n++) {
                if (!changed[n])
                    continue;
                if (n < slot_xmm && numbers++ >= mapped_numbers) {       // no register left for it: from here on it is in the block
                    slot_to_state(n);
                    changed.reset(n);
                    continue;
                }
                operands.push_back(ir.CreateLoad(slot[n]->getAllocatedType(), slot[n]));
                constraints += n < slot_xmm ? ",r" : ",^wa";
                registers.emplace_back(n, n < slot_xmm ? "$" + std::to_string(next_operand) : "${" + std::to_string(next_operand) + ":x}");
                next_operand++;
            }
            for (u32 l = 1; l <= a.labels; l++)
                text += map_entry(l, a.pc, registers);
            constraints += a.clobbers.empty() ? ",~{memory}" : "," + a.clobbers + ",~{memory}";
            std::vector<llvm::Type *> types;
            for (Value *v : operands)
                types.push_back(v->getType());
            llvm::FunctionType *type = llvm::FunctionType::get(a.call->getType(), types, false);
            llvm::CallInst *c = ir.CreateCall(type, llvm::InlineAsm::get(type, text, constraints, true), operands);
            c->setAttributes(a.call->getAttributes());
            i.replaceAllUsesWith(c);
            i.eraseFromParent();
        }
    }
    for (auto *list : {&boundaries, &reloads})
        for (llvm::CallInst *c : *list)
            c->eraseFromParent();
    for (auto &s : settles)
        const_cast<llvm::Instruction *>(s.first)->eraseFromParent();
}

// operands

Value *frame::gpr(u32 n, u32 bits, bool high) {
    Value *v = ir.CreateLoad(ir.getInt64Ty(), slot[n]);
    return ir.CreateTrunc(high ? ir.CreateLShr(v, 8) : v, ir.getIntNTy(bits));
}

void frame::set_gpr(u32 n, Value *v, bool high) {
    u32 bits = v->getType()->getIntegerBitWidth();
    if (bits < 32) {
        u64 mask = ((u64{1} << bits) - 1) << (high ? 8 : 0);
        Value *part = ir.CreateZExt(v, ir.getInt64Ty());
        v = ir.CreateOr(ir.CreateAnd(gpr(n), ir.getInt64(~mask)), high ? ir.CreateShl(part, 8) : part);
    }
    ir.CreateStore(ir.CreateZExt(v, ir.getInt64Ty()), slot[n]);
}

Value *frame::read(const operand &o) {
    if (o.kind == p18::gpr)
        return gpr(o.reg, o.size, o.high);
    if (o.kind == immediate)
        return number(o.size, u64(o.value));
    if (o.kind == memory)
        return guest_load(address(o), o.size);
    llvm::report_fatal_error("read: an operand that is no number");
}

Value *frame::read(const operand &o, u32 bits) {
    return o.kind == immediate ? number(bits, u64(o.value)) : ir.CreateSExtOrTrunc(read(o), ir.getIntNTy(bits));
}

void frame::write(const operand &o, Value *v) {
    if (o.kind == p18::gpr)
        set_gpr(o.reg, v, o.high);
    else if (o.kind == memory)
        guest_store(address(o), v);
    else
        llvm::report_fatal_error("write: an operand that is no place");
}

Value *frame::offset(const operand &o, s64 sp_moved) {
    u64 plain = u64(o.value) + (o.reg == base_rip ? next : 0) + (o.reg == 4 ? u64(sp_moved) : 0);
    Value *at = number(64, plain);
    if (o.index != no_register)
        at = ir.CreateAdd(ir.CreateMul(gpr(o.index), number(64, o.scale)), at);
    if (o.reg < base_rip)
        at = ir.CreateAdd(gpr(o.reg), at);
    return address_bits == 64 ? at : ir.CreateAnd(at, ir.getInt64((u64{1} << address_bits) - 1));
}

Value *frame::address(const operand &o, s64 sp_moved) {
    Value *at = offset(o, sp_moved);
    if (o.segment == seg_fs || o.segment == seg_gs)
        at = ir.CreateAdd(at, field(o.segment == seg_fs ? offsetof(state, fs_base) : offsetof(state, gs_base), ir.getInt64Ty()));
    return opt.guest == mode_32 ? ir.CreateAnd(at, ir.getInt64(0xFFFFFFFF)) : at;
}

Value *frame::sp() { return opt.guest == mode_32 ? ir.CreateZExt(gpr(4, 32), ir.getInt64Ty()) : gpr(4); }
void frame::set_sp(Value *v) { set_gpr(4, v); }
Value *frame::moved_sp(Value *sp, s64 by) {
    Value *v = ir.CreateAdd(sp, number(64, u64(by)));
    return opt.guest == mode_32 ? ir.CreateAnd(v, ir.getInt64(0xFFFFFFFF)) : v;
}

// XMM registers. The low half is in doubleword 0, the left one; LLVM counts lanes from the left on a big host and from
// the right on a little one. This is the only place that knows.

u32 frame::lane(u32 bits, u32 n) const {
    u32 from_left = n ^ (64 / bits - 1);
    return opt.little ? 128 / bits - 1 - from_left : from_left;
}

Value *frame::xmm(u32 n) {
    return current && current->quick ? current->xmm(n) : ir.CreateLoad(xmm_type, slot[slot_xmm + n]);
}
void frame::set_xmm(u32 n, Value *v) {
    if (current && current->quick)
        current->set_xmm(n, v);
    else
        ir.CreateStore(as_xmm(v), slot[slot_xmm + n]);
}

Value *frame::as(Value *v, llvm::Type *lane_type) {
    return ir.CreateBitCast(v, llvm::FixedVectorType::get(lane_type, 128 / lane_type->getScalarSizeInBits()));
}

Value *frame::shuffle(Value *a, Value *b, llvm::ArrayRef<int> mask) {
    u32 bits = a->getType()->getScalarSizeInBits(), n = 128 / bits;
    std::vector<int> turned(n);
    for (u32 k = 0; k < n; k++)
        turned[lane(bits, k)] = mask[k] < 0 ? -1 : int(u32(mask[k]) < n ? lane(bits, u32(mask[k])) : n + lane(bits, u32(mask[k]) - n));
    return ir.CreateShuffleVector(a, b, turned);
}

// flags

static u32 place(flag f) {
    static const u32 places[] = {at_cf, at_pf, at_af, at_zf, at_sf, at_of};
    return places[u32(f)];
}

Value *frame::read_flag(flag which) { return ir.CreateLoad(ir.getInt1Ty(), one_flag[u32(which)]); }

Value *frame::condition(u32 n) {
    llvm::AllocaInst *of[] = {one_flag[u32(flag::of)], one_flag[u32(flag::cf)], one_flag[u32(flag::zf)], below_equal,
                              one_flag[u32(flag::sf)], one_flag[u32(flag::pf)], less, less_equal};
    Value *v = ir.CreateLoad(ir.getInt1Ty(), of[n >> 1]);
    return n & 1 ? ir.CreateNot(v) : v;
}

void frame::derive_flags() {
    Value *l = ir.CreateXor(read_flag(flag::sf), read_flag(flag::of)), *z = read_flag(flag::zf);
    ir.CreateStore(l, less);
    ir.CreateStore(ir.CreateOr(l, z), less_equal);
    ir.CreateStore(ir.CreateOr(read_flag(flag::cf), z), below_equal);
}

void frame::spread_flags(Value *word) {
    for (u32 f = 0; f < 6; f++)
        ir.CreateStore(ir.CreateTrunc(ir.CreateLShr(word, place(flag(f))), ir.getInt1Ty()), one_flag[f]);
    derive_flags();
}

void frame::set_record(u64 kind, u32 bits, Value *result, Value *operand, Value *word) {
    ir.CreateStore(number(64, kind | u64{bits} << 8), slot[slot_flags]);
    if (result)
        ir.CreateStore(wide(result), slot[slot_flags + 1]);
    if (operand)
        ir.CreateStore(wide(operand), slot[slot_flags + 2]);
    ir.CreateStore(word, slot[slot_flags + 3]);
}

void frame::set_flags_result(Value *result, Value *cf, Value *af, Value *of) {
    Value *zero = llvm::ConstantInt::get(result->getType(), 0);
    Value *ones = ir.CreateUnaryIntrinsic(llvm::Intrinsic::ctpop, ir.CreateTrunc(result, ir.getInt8Ty()));
    ir.CreateStore(ir.CreateICmpEQ(result, zero), one_flag[u32(flag::zf)]);
    ir.CreateStore(ir.CreateICmpSLT(result, zero), one_flag[u32(flag::sf)]);
    ir.CreateStore(ir.CreateNot(ir.CreateTrunc(ones, ir.getInt1Ty())), one_flag[u32(flag::pf)]);
    Value *word = number(64, 0);
    for (auto [f, v] : {std::pair{flag::cf, cf}, {flag::af, af}, {flag::of, of}}) {
        if (v)
            ir.CreateStore(v, one_flag[u32(f)]);
        word = ir.CreateOr(word, ir.CreateShl(ir.CreateZExt(read_flag(f), ir.getInt64Ty()), place(f)));
    }
    derive_flags();
    set_record(flags_result, result->getType()->getIntegerBitWidth(), result, nullptr, word);
}

void frame::set_flags_logic(Value *result) {
    set_flags_result(result, ir.getFalse(), ir.getFalse(), ir.getFalse());
}

static Value *bit_4(llvm::IRBuilder<> &ir, Value *a, Value *b, Value *result) {
    return ir.CreateTrunc(ir.CreateLShr(ir.CreateXor(ir.CreateXor(a, b), result), 4), ir.getInt1Ty());
}

void frame::set_flags_add(Value *a, Value *b, Value *result, Value *carry) {
    Value *zero = llvm::ConstantInt::get(result->getType(), 0);
    Value *cf = ir.CreateICmpULT(result, b);
    if (carry)
        cf = ir.CreateOr(cf, ir.CreateAnd(carry, ir.CreateICmpEQ(result, b)));
    Value *of = ir.CreateICmpSLT(ir.CreateAnd(ir.CreateXor(a, result), ir.CreateXor(b, result)), zero);
    set_flags_result(result, cf, bit_4(ir, a, b, result), of);
    set_record(flags_add, result->getType()->getIntegerBitWidth(), result, b, carry ? ir.CreateZExt(carry, ir.getInt64Ty()) : number(64, 0));
}

void frame::set_flags_sub(Value *a, Value *b, Value *result, Value *borrow) {
    Value *zero = llvm::ConstantInt::get(result->getType(), 0);
    Value *cf = ir.CreateICmpULT(a, b);
    if (borrow)
        cf = ir.CreateOr(cf, ir.CreateAnd(borrow, ir.CreateICmpEQ(a, b)));
    Value *of = ir.CreateICmpSLT(ir.CreateAnd(ir.CreateXor(a, b), ir.CreateXor(a, result)), zero);
    set_flags_result(result, cf, bit_4(ir, a, b, result), of);
    if (!borrow) {                                       // one compare each, for the conditions of cmp and sub
        ir.CreateStore(ir.CreateICmpEQ(a, b), one_flag[u32(flag::zf)]);
        ir.CreateStore(ir.CreateICmpSLT(a, b), less);
        ir.CreateStore(ir.CreateICmpSLE(a, b), less_equal);
        ir.CreateStore(ir.CreateICmpULE(a, b), below_equal);
    }
    set_record(flags_sub, result->getType()->getIntegerBitWidth(), result, b, borrow ? ir.CreateZExt(borrow, ir.getInt64Ty()) : number(64, 0));
}

Value *frame::eflags() {
    Value *word = ir.CreateLoad(ir.getInt64Ty(), slot[slot_flags + 4]);
    for (u32 f = 0; f < 6; f++)
        word = ir.CreateOr(word, ir.CreateShl(ir.CreateZExt(read_flag(flag(f)), ir.getInt64Ty()), place(flag(f))));
    return word;
}

void frame::set_eflags(Value *v, u64 mask) {
    Value *word = ir.CreateOr(ir.CreateAnd(eflags(), number(64, ~mask)), ir.CreateAnd(v, number(64, mask)));
    if (mask & six_flags) {
        spread_flags(word);
        set_record(flags_plain, 0, nullptr, nullptr, ir.CreateAnd(word, number(64, six_flags)));
    }
    if (mask & ~six_flags)
        ir.CreateStore(ir.CreateAnd(word, number(64, ~six_flags)), slot[slot_flags + 4]);
}

void frame::set_flag(flag which, Value *v) {
    set_eflags(ir.CreateShl(ir.CreateZExt(v, ir.getInt64Ty()), place(which)), u64{1} << place(which));
}

// control

// The runtime starts the host's stack again and goes on at the address; the state block has all.
void frame::drop_stack(Value *to) {
    llvm::FunctionType *type = llvm::FunctionType::get(ir.getVoidTy(), {ir.getPtrTy(), ir.getInt64Ty()}, false);
    llvm::CallInst *c = ir.CreateCall(module.getOrInsertFunction("p18_drop_stack", type), {block_of_state, to});
    c->setDoesNotThrow();
    c->setDoesNotReturn();
    ir.CreateUnreachable();
}

// Reads the thread's poll page, where the runtime can stop it; `to` is where the guest goes on. It stands before each jump that
// may close a loop, so that no thread goes on for ever without one: in the region a jump backwards, else every one whose
// address is not known before, and a call that came back somewhere else. The fault has a way of its own out of the region, whose
// address the map tells, so that nothing but the load is on the other.
void frame::poll(Value *to) {
    llvm::BasicBlock *on = new_block(), *leaves = new_block();
    llvm::FunctionType *type = llvm::FunctionType::get(ir.getVoidTy(), {ir.getPtrTy()}, false);
    ir.CreateCallBr(type, llvm::InlineAsm::get(type, "1:\tlbz 0,0($0)\n\t.pushsection p18map,\"a\",@progbits\n\t.balign 4\n\t.4byte 1b-.\n\t"
                                                     ".8byte ${1:l}-1b\n\t.byte 1,0\n\t.popsection", "b,!i,~{r0},~{memory}", true),
                    on, {leaves}, {poll_page});
    stopped[leaves] = on;
    ir.SetInsertPoint(leaves);
    boundary();
    drop_stack(to);
    ir.SetInsertPoint(on);
}

// The block a jump goes to: that of the address, or before it one that polls.
llvm::BasicBlock *frame::turn(u64 to) {
    llvm::BasicBlock *there = block(to);
    if (to > pc)
        return there;
    llvm::BasicBlock *here = ir.GetInsertBlock(), *before = new_block();
    ir.SetInsertPoint(before);
    poll(number(64, to));
    ir.CreateBr(there);
    ir.SetInsertPoint(here);
    return before;
}

void frame::jump(u64 target) {
    ir.CreateBr(turn(target));
    ended = true;
}

void frame::branch(Value *taken, u64 target) {
    llvm::BasicBlock *there = turn(target), *on = block(next);
    ir.CreateCondBr(taken, there, on);
    ended = true;
}

void frame::leave(Value *target) {
    boundary();
    ir.CreateRet(target);
    ended = true;
}

void frame::jump(Value *target, llvm::ArrayRef<u64> known) {
    llvm::BasicBlock *other = new_block();
    llvm::SwitchInst *to = ir.CreateSwitch(target, other, u32(known.size()));
    for (u64 k : known)
        to->addCase(number(64, k), turn(k));
    ir.SetInsertPoint(other);
    poll(target);
    leave(target);
}

// The host address of the region at a guest address: the thread's table (state.h `lookup`), else what p18_find says.
Value *frame::region_at(Value *at) {
    llvm::Type *pointer = ir.getPtrTy(), *byte = ir.getInt8Ty();
    llvm::BasicBlock *missed = new_block(), *found = new_block();
    static_assert(lookup_entries == 1 << 16 && sizeof(lookup_entry) == 16);
    Value *place = ir.CreateShl(ir.CreateAnd(at, number(64, lookup_entries - 1)), 4);
    Value *entry = ir.CreateInBoundsGEP(byte, field(offsetof(state, lookup), pointer), place);
    Value *whose = ir.CreateAlignedLoad(ir.getInt64Ty(), entry, llvm::Align(8));
    Value *there = ir.CreateAlignedLoad(pointer, ir.CreateInBoundsGEP(byte, entry, number(64, offsetof(lookup_entry, code))), llvm::Align(8));
    llvm::BasicBlock *here = ir.GetInsertBlock();
    ir.CreateCondBr(ir.CreateICmpEQ(whose, at), found, missed, llvm::MDBuilder(ir.getContext()).createLikelyBranchWeights());
    ir.SetInsertPoint(missed);
    llvm::FunctionType *type = llvm::FunctionType::get(pointer, {pointer, ir.getInt64Ty()}, false);
    llvm::CallInst *made = ir.CreateCall(module.getOrInsertFunction("p18_find", type), {block_of_state, at});
    made->setDoesNotThrow();
    ir.CreateBr(found);
    ir.SetInsertPoint(found);
    llvm::PHINode *code = ir.CreatePHI(pointer, 2);
    code->addIncoming(there, here);
    code->addIncoming(made, missed);
    return code;
}

void frame::call_region(Value *target, Value *sp) {
    llvm::Type *i64 = ir.getInt64Ty();
    llvm::FunctionType *type = function->getFunctionType();
    llvm::MDNode *likely = llvm::MDBuilder(ir.getContext()).createLikelyBranchWeights();
    llvm::MDNode *unlikely = llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights();
    llvm::BasicBlock *full = new_block(), *room = new_block(), *look = new_block(), *came = new_block(), *elsewhere = new_block(),
                     *gone = new_block(), *back = new_block();
    boundary();
    // no room left on the host's stack: nothing on it is needed, the runtime starts it again and goes on at `target`
    Value *r1 = ir.CreateIntrinsic(llvm::Intrinsic::read_register, {i64},
                                   {llvm::MetadataAsValue::get(ir.getContext(), llvm::MDNode::get(ir.getContext(), llvm::MDString::get(ir.getContext(), "r1")))});
    ir.CreateCondBr(ir.CreateICmpULT(r1, field(offsetof(state, host_stack_limit), i64)), full, room, unlikely);
    ir.SetInsertPoint(full);
    drop_stack(target);

    ir.SetInsertPoint(came);
    llvm::PHINode *at = ir.CreatePHI(i64, 2);
    ir.SetInsertPoint(look);
    llvm::PHINode *wanted = ir.CreatePHI(i64, 2);
    auto run = [&](llvm::FunctionCallee region) {
        llvm::CallInst *c = ir.CreateCall(region, {block_of_state});
        c->setDoesNotThrow();
        at->addIncoming(c, ir.GetInsertBlock());
        ir.CreateBr(came);
    };
    run({type, region_at(wanted)});

    ir.SetInsertPoint(room);
    std::string name;
    if (const auto *fixed = llvm::dyn_cast<llvm::ConstantInt>(target); fixed && opt.region)
        name = opt.region(fixed->getZExtValue());
    if (name.empty()) {
        wanted->addIncoming(target, room);
        ir.CreateBr(look);
    } else {
        run(module.getOrInsertFunction(name, type));
    }

    ir.SetInsertPoint(came);
    ir.CreateCondBr(ir.CreateICmpEQ(at, number(64, next)), back, elsewhere, likely);
    // Somewhere else: with its return address still on the stack the called code has jumped, and is gone on with from here;
    // else the program has left this call for good, and whoever called this region sees to it.
    ir.SetInsertPoint(elsewhere);
    poll(at);
    wanted->addIncoming(at, ir.GetInsertBlock());
    ir.CreateCondBr(ir.CreateICmpULT(field(slot_offset(4), i64), sp), look, gone);
    ir.SetInsertPoint(gone);
    ir.CreateRet(at);
    ir.SetInsertPoint(back);
    fill();
    ir.CreateBr(block(next));
    ended = true;
}

void frame::trap(u32 vector, u64 error, bool after) {
    llvm::FunctionType *type = llvm::FunctionType::get(ir.getInt64Ty(), {ir.getPtrTy(), ir.getInt64Ty(), ir.getInt64Ty()}, false);
    set_field(offsetof(state, rip), number(64, after ? next : pc));
    boundary();
    ir.CreateRet(ir.CreateCall(module.getOrInsertFunction("p18_trap", type), {block_of_state, number(64, vector), number(64, error)}));
    ended = true;
}

void frame::trap_if(Value *when, u32 vector, u64 error) {
    llvm::BasicBlock *bad = new_block(), *good = new_block();
    ir.CreateCondBr(when, bad, good);
    ir.SetInsertPoint(bad);
    trap(vector, error);
    ended = false;
    ir.SetInsertPoint(good);
}

// routines

Value *frame::call(const char *routine, llvm::Type *type, values arguments) {
    std::vector<llvm::Type *> types;
    for (Value *v : arguments) {
        if (v->getType()->isIntegerTy() && !v->getType()->isIntegerTy(64))
            llvm::report_fatal_error("a routine takes numbers of 64 bits only");
        types.push_back(v->getType());
    }
    llvm::CallInst *c = ir.CreateCall(module.getOrInsertFunction(routine, llvm::FunctionType::get(type, types, false)), arguments);
    c->setDoesNotAccessMemory();
    c->setDoesNotThrow();
    c->addFnAttr(llvm::Attribute::WillReturn);
    return c;
}

Value *frame::call_with_state(const char *routine, llvm::Type *type, values arguments, bool changes_state) {
    std::vector<Value *> all{block_of_state};
    std::vector<llvm::Type *> types{ir.getPtrTy()};
    for (Value *v : arguments) {
        if (v->getType()->isIntegerTy() && !v->getType()->isIntegerTy(64))
            llvm::report_fatal_error("a routine takes numbers of 64 bits only");
        all.push_back(v);
        types.push_back(v->getType());
    }
    set_field(offsetof(state, rip), number(64, pc));
    boundary();
    llvm::CallInst *c = ir.CreateCall(module.getOrInsertFunction(routine, llvm::FunctionType::get(type, types, false)), all);
    c->setDoesNotThrow();
    if (changes_state)
        fill();
    return c;
}

}  // namespace p18
