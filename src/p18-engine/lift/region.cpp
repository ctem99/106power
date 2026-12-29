// What region.h says of the frames of all guests; memory.cpp has the accesses.
#include "region.h"

#include <llvm/IR/CFG.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/Support/ErrorHandling.h>

namespace p18 {

using llvm::Value;

region_frame::region_frame(llvm::Module &m, const region_options &o, const guest_registers &r, const std::string &name, const code &c)
    : ir(m.getContext()), shared(o), layout(r), module(m), source(c), xmm_type(llvm::FixedVectorType::get(ir.getInt64Ty(), 2)) {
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
}

void region_frame::make(u64 entry) {
    ir.SetInsertPoint(new_block());
    make_slots();
    poll_page = field(offsetof(state, poll_page), ir.getPtrTy());
    fill();
    ir.CreateBr(block(entry));

    while (!waiting.empty()) {
        u64 at = waiting.back();
        waiting.pop_back();
        ir.SetInsertPoint(blocks[at]);
        for (ended = false; !ended;) {
            if (!holds_code(at) || (at != entry && shared.cut && shared.cut(at))) {
                leave(number(64, at));
                break;
            }
            pc = at;
            read_instruction(at);
            for (u64 page = at & -4096ull; page < next || page <= at; page += 4096)
                code_pages.insert(page);
            llvm::BasicBlock *before = ir.GetInsertBlock();
            size_t written = before->size();
            u32 family;
            if (!lift_instruction(&family)) {
                if (ir.GetInsertBlock() != before || before->size() != written || ended)
                    llvm::report_fatal_error("a family wrote IR for an instruction it does not translate");
                untranslated.emplace_back(at, family);
                set_field(layout.pc, number(64, pc));
                boundary();
                ir.CreateRet(ir.CreateCall(module.getOrInsertFunction("p18_untranslated", function->getFunctionType()), {block_of_state}));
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
    if (!shared.only_search)
        finish();
}

// slots and the state block

Value *region_frame::field(Value *at, llvm::Type *type) {
    return ir.CreateAlignedLoad(type, ir.CreateInBoundsGEP(ir.getInt8Ty(), block_of_state, at), llvm::Align(8));
}

void region_frame::set_field(Value *at, Value *v) {
    ir.CreateAlignedStore(v, ir.CreateInBoundsGEP(ir.getInt8Ty(), block_of_state, at), llvm::Align(8));
}

Value *region_frame::field(u64 at, llvm::Type *type) { return field(number(64, at), type); }
void region_frame::set_field(u64 at, Value *v) { set_field(number(64, at), v); }

// Between an XMM register and the block, which has its low half first on either host.
Value *region_frame::halves(Value *v) {
    return ir.CreateShuffleVector(v, llvm::ArrayRef<int>{int(lane(64, 0)), int(lane(64, 1))});
}

Value *region_frame::slot_from_state(u32 n) {
    if (n < layout.first_vector)
        return field(slot_offset(n), ir.getInt64Ty());
    Value *v = field(slot_offset(n), xmm_type);
    return halves(v);
}

void region_frame::slots_from_state() {
    for (u32 n = 0; n < slot.size(); n++)
        if (slot[n])
            ir.CreateStore(slot_from_state(n), slot[n]);
}

void region_frame::slot_to_state(u32 n) {
    Value *v = ir.CreateLoad(slot[n]->getAllocatedType(), slot[n]);
    set_field(slot_offset(n), n < layout.first_vector ? v : halves(v));
}


// The block that begins at a guest address; made and put on the list when there is none. A jump into the middle of an
// instruction or of a block gets a block of its own, so nothing is ever cut in two.
llvm::BasicBlock *region_frame::block(u64 at) {
    llvm::BasicBlock *&b = blocks[at];
    if (!b) {
        b = new_block();
        waiting.push_back(at);
        if (blocks.size() > 1)                           // all but the entry
            came_from.emplace(at, pc);
    }
    return b;
}

bool region_frame::holds_code(u64 at) const { return at - source.address < source.length && at >= source.first && at < source.end; }

const u8 *region_frame::guest_bytes(u64 at, u64 count) const {
    u64 offset = at - source.address;
    return offset <= source.length && count <= source.length - offset ? source.bytes + offset : nullptr;
}


void region_frame::settle(u32 writes) { settles[ir.CreateCall(settle_mark)] = writes; }

// The slots whose values somebody asks for from the start of each block on. One that is written on all ways before it is read,
// before an access, which would show it if it faulted, and before the state block is written, is not asked for: a poll need not
// store it, and LLVM need not make a value in each turn of a loop that x86's instructions leave behind and nobody uses.
std::map<const llvm::BasicBlock *, region_frame::asked> region_frame::asked_later() {
    std::map<const Value *, u32> number_of;
    for (u32 n = 0; n < slot.size(); n++)
        if (slot[n])
            number_of[slot[n]] = n;
    for (u32 n = 0; n < of_flags.size(); n++)
        number_of[of_flags[n]] = most_slots + n;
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
                            for (u32 k = 1; n->second == layout.first_flag && k < 4; k++)       // set_record: the others are its own, or not looked at
                                now.reset(layout.first_flag + k);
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
        bool flags = false;
        for (u32 n = 0; n < now.size(); n++)
            flags |= now[n] && (n >= most_slots || (n >= layout.first_flag && n < layout.first_flag + 4));
        for (u32 n = layout.first_flag; n < layout.first_flag + 4; n++)
            now[n] = flags;
    }
    return at_start;
}

void region_frame::finish() {
    put_barriers();
    using set = std::bitset<most_slots>;
    std::map<const Value *, u32> number_of;
    for (u32 n = 0; n < slot.size(); n++)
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
                    for (u32 n = 0, numbers = 0; n < layout.first_vector; n++)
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
                    for (u32 n = 0; n < slot.size(); n++)
                        if (changed[n] && (!stopped.count(&b) || asked_from.at(&b)[n]))
                            slot_to_state(n);
                } else if (auto s = settled.find(&i); s != settled.end()) {
                    ir.SetInsertPoint(&i);
                    for (u32 n = 0; n < layout.first_vector; n++)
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
            for (u32 n = 0; n < slot.size(); n++) {
                if (!changed[n])
                    continue;
                if (n < layout.first_vector && numbers++ >= mapped_numbers) {       // no register left for it: from here on it is in the block
                    slot_to_state(n);
                    changed.reset(n);
                    continue;
                }
                operands.push_back(ir.CreateLoad(slot[n]->getAllocatedType(), slot[n]));
                constraints += n < layout.first_vector ? ",r" : ",^wa";
                registers.emplace_back(n, n < layout.first_vector ? "$" + std::to_string(next_operand) : "${" + std::to_string(next_operand) + ":x}");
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


// Vector registers. The low half is in doubleword 0, the left one; LLVM counts lanes from the left on a big host and from
// the right on a little one. This is the only place that knows.

u32 region_frame::lane(u32 bits, u32 n) const {
    u32 from_left = n ^ (64 / bits - 1);
    return shared.little ? 128 / bits - 1 - from_left : from_left;
}


Value *region_frame::as(Value *v, llvm::Type *lane_type) {
    return ir.CreateBitCast(v, llvm::FixedVectorType::get(lane_type, 128 / lane_type->getScalarSizeInBits()));
}

Value *region_frame::shuffle(Value *a, Value *b, llvm::ArrayRef<int> mask) {
    u32 bits = a->getType()->getScalarSizeInBits(), n = 128 / bits;
    std::vector<int> turned(n);
    for (u32 k = 0; k < n; k++)
        turned[lane(bits, k)] = mask[k] < 0 ? -1 : int(u32(mask[k]) < n ? lane(bits, u32(mask[k])) : n + lane(bits, u32(mask[k]) - n));
    return ir.CreateShuffleVector(a, b, turned);
}

// All four bits are named, since it writes them all. One that raises flags in FPSCR stays where it is: before an access that
// faults they would be up too early.
llvm::CallInst *region_frame::compared(llvm::IRBuilder<> &ir, const std::string &name, u32 field, bool raises, Value *a, Value *b) {
    const std::string cr = "cr" + std::to_string(field), wa = a->getType()->isVectorTy() ? ",^wa" : ",^ws";
    const std::string text = name + std::to_string(field) + ",${4:x}" + (b ? ",${5:x}" : "");
    const std::string constraints = "={" + cr + "lt},={" + cr + "gt},={" + cr + "eq},={" + cr + "un}" + wa + (b ? wa : "");
    llvm::Type *bit = ir.getInt1Ty(), *bits = llvm::StructType::get(bit, bit, bit, bit);
    llvm::SmallVector<Value *, 2> operands{a};
    if (b)
        operands.push_back(b);
    auto *type = llvm::FunctionType::get(bits, llvm::SmallVector<llvm::Type *, 2>(operands.size(), a->getType()), false);
    llvm::CallInst *c = ir.CreateCall(type, llvm::InlineAsm::get(type, text, constraints, raises), operands);
    if (!raises)
        c->setDoesNotAccessMemory();
    c->addFnAttr(llvm::Attribute::NoUnwind);
    c->addFnAttr(llvm::Attribute::WillReturn);
    return c;
}

// control

// The runtime starts the host's stack again and goes on at the address; the state block has all.
void region_frame::drop_stack(Value *to) {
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
void region_frame::poll(Value *to) {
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
llvm::BasicBlock *region_frame::turn(u64 to) {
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

void region_frame::jump(u64 target) {
    ir.CreateBr(turn(target));
    ended = true;
}

void region_frame::branch(Value *taken, u64 target) {
    llvm::BasicBlock *there = turn(target), *on = block(next);
    ir.CreateCondBr(taken, there, on);
    ended = true;
}

void region_frame::leave(Value *target) {
    boundary();
    ir.CreateRet(target);
    ended = true;
}

void region_frame::jump(Value *target, llvm::ArrayRef<u64> known) {
    llvm::BasicBlock *other = new_block();
    llvm::SwitchInst *to = ir.CreateSwitch(target, other, u32(known.size()));
    for (u64 k : known)
        to->addCase(number(64, k), turn(k));
    ir.SetInsertPoint(other);
    poll(target);
    leave(target);
}

std::vector<u64> region_frame::known_targets(std::vector<u64> known) const {
    if (!shared.tables)
        return known;
    auto [found, first] = shared.tables->try_emplace(pc);
    std::vector<u64> &most = found->second;
    if (known.size() > most.size()) {
        for (u64 to : known)                              // a region made before has no case for them all
            if (!first)
                shared.region(to);
        most = known;
    }
    return most;
}

// The host address of the region at a guest address: the thread's table (state.h `lookup`), else what p18_find says.
Value *region_frame::region_at(Value *at) {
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

void region_frame::call_region(Value *target, llvm::function_ref<Value *(Value *)> still) {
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
    if (const auto *fixed = llvm::dyn_cast<llvm::ConstantInt>(target); fixed && shared.region)
        name = shared.region(fixed->getZExtValue());
    if (name.empty()) {
        wanted->addIncoming(target, room);
        ir.CreateBr(look);
    } else {
        run(module.getOrInsertFunction(name, type));
    }

    ir.SetInsertPoint(came);
    ir.CreateCondBr(ir.CreateICmpEQ(at, number(64, next)), back, elsewhere, likely);
    // Somewhere else: while the called code has only jumped (`still`) it is gone on with from here; else the program has left this call for good, and whoever called this region sees to it.
    ir.SetInsertPoint(elsewhere);
    poll(at);
    wanted->addIncoming(at, ir.GetInsertBlock());
    ir.CreateCondBr(still(at), look, gone);
    ir.SetInsertPoint(gone);
    ir.CreateRet(at);
    ir.SetInsertPoint(back);
    fill();
    ir.CreateBr(block(next));
    ended = true;
}


// routines

Value *region_frame::call(const char *routine, llvm::Type *type, values arguments) {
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

Value *region_frame::call_with_state(const char *routine, llvm::Type *type, values arguments, bool changes_state) {
    std::vector<Value *> all{block_of_state};
    std::vector<llvm::Type *> types{ir.getPtrTy()};
    for (Value *v : arguments) {
        if (v->getType()->isIntegerTy() && !v->getType()->isIntegerTy(64))
            llvm::report_fatal_error("a routine takes numbers of 64 bits only");
        all.push_back(v);
        types.push_back(v->getType());
    }
    set_field(layout.pc, number(64, pc));
    boundary();
    llvm::CallInst *c = ir.CreateCall(module.getOrInsertFunction(routine, llvm::FunctionType::get(type, types, false)), all);
    c->setDoesNotThrow();
    if (changes_state)
        fill();
    return c;
}


}  // namespace p18
