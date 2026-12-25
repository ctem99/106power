// Chains of floating point: chain.h says what they are and which tests may be left out.
#include "chain.h"

#include <llvm/IR/Instructions.h>
#include <llvm/IR/MDBuilder.h>

#include <algorithm>

namespace p18 {

using llvm::BasicBlock;
using llvm::Value;

// instructions

// The width of the lanes an instruction of sse_fp calculates with, if there is a quick translation of it; else 0.
static u32 calculates(const insn &i) {
    switch (i.op) {
#define EACH(form) \
    case op_add##form: case op_sub##form: case op_mul##form: case op_div##form: case op_sqrt##form: \
    case op_min##form: case op_max##form: case op_cmp##form:
    EACH(ps) EACH(ss) case op_comiss: case op_ucomiss: return 32;
    EACH(pd) EACH(sd) case op_comisd: case op_ucomisd: return 64;
#undef EACH
    default: return 0;
    }
}

static bool sets_flags_only(const insn &i) {
    return i.op == op_comiss || i.op == op_ucomiss || i.op == op_comisd || i.op == op_ucomisd;
}

static bool takes_flags(const insn &i) {                 // and chooses by them, without a jump
    return (i.op >= op_cmovo && i.op <= op_cmovg) || (i.op >= op_seto && i.op <= op_setg);
}

static bool uses_memory(const insn &i) {
    return std::any_of(i.operands, i.operands + i.count, [](const operand &o) { return o.kind == memory; });
}

static bool is_move(const insn &i) {                     // of a whole XMM register
    return i.op == op_movaps || i.op == op_movapd || i.op == op_movdqa || i.op == op_movups || i.op == op_movupd || i.op == op_movdqu;
}

static bool makes_zero(const insn &i) {                  // xor of a register with itself
    return (i.op == op_xorps || i.op == op_xorpd || i.op == op_pxor) && i.operands[0].kind == xmm_register &&
           i.operands[1].kind == xmm_register && i.operands[0].reg == i.operands[1].reg;
}

// Whether tests may be outstanding over an instruction that does not calculate; `lanes`: the width of the lanes that have to
// stay whole, 0 when there are none yet.
static bool transparent(const insn &i, u32 lanes) {
    if (i.op == op_lea)
        return true;
    if (uses_memory(i))
        return false;
    if (is_move(i) || makes_zero(i) || takes_flags(i))
        return true;
    switch (i.op) {
    case op_mov: case op_movzx: case op_movsx: case op_movsxd: case op_xchg: case op_bswap:
    case op_cbw: case op_cwde: case op_cdqe: case op_cwd: case op_cdq: case op_cqo:
    case op_add: case op_adc: case op_sub: case op_sbb: case op_cmp: case op_and: case op_or: case op_xor: case op_test:
    case op_inc: case op_dec: case op_neg: case op_not:
    case op_shl: case op_shr: case op_sar:
        return true;
    case op_movsd: case op_movhlps: case op_movlhps: case op_shufpd: case op_unpcklpd: case op_unpckhpd:
    case op_punpcklqdq: case op_punpckhqdq:
        return true;
    case op_movss: case op_shufps: case op_unpcklps: case op_unpckhps: case op_pshufd: case op_punpckldq: case op_punpckhdq:
        return lanes <= 32;
    default:
        return false;
    }
}

// Whether a chain may go over it: one way on, and MXCSR keeps its mode.
static bool may_lie_in(const insn &i) {
    switch (i.family) {
    case family_moves: case family_arithmetic: case family_shifts: case family_muldiv:
    case family_sse_int: case family_sse_cvt: case family_sse3: case family_sse4:
        return true;
    case family_sse_fp:
        return i.op != op_ldmxcsr && i.op != op_stmxcsr;
    default:
        return false;
    }
}

void chain::find_end(const insn &i) {
    enum : u32 { longest = 160, widest_gap = 8 };
    insn n = i;
    u64 at = f.next;
    bool flags = sets_flags_only(i);                     // its last operation sets flags, and nobody has yet written over them
    for (u32 count = 1, gap = 0; count < longest && gap <= widest_gap; count++) {
        if (!f.holds_code(at) || f.blocks.count(at) || (f.opt.cut && f.opt.cut(at)))
            return;
        decode(f.guest_bytes(at, 1), u32(f.source.length - (at - f.source.address)), f.opt.guest, &n);
        if (n.exception != none || !(f.opt.lifted >> n.family & 1))
            return;
        if (flags && ((n.op >= op_jo && n.op <= op_jg) || (takes_flags(n) && !uses_memory(n))))
            last = at;                                   // it belongs to the comparison
        if (!may_lie_in(n))
            return;
        gap++;
        if (calculates(n)) {
            last = at;
            gap = 0;
            flags = sets_flags_only(n);
        } else if (n.family == family_arithmetic || n.family == family_shifts || n.family == family_muldiv) {
            flags = false;
        }
        at += n.length;
    }
}

// What the registers hold when the chain begins, as far back as its block goes.
void chain::look_back() {
    std::vector<insn> way;
    u64 at = f.pc;
    insn i;
    while (way.size() < 32 && !f.blocks.count(at) && f.before(at, &at, &i))
        way.push_back(i);
    for (; !way.empty(); way.pop_back())
        note(way.back());
}

void chain::note(const insn &i) {
    if (!i.count || i.operands[0].kind != xmm_register || sets_flags_only(i))
        return;
    bool copy = !uses_memory(i) && !calculates(i) && i.count > 1 && i.operands[1].kind == xmm_register && transparent(i, 0);
    bool &to = fresh[i.operands[0].reg];
    to = !copy || fresh[i.operands[1].reg] || (!is_move(i) && to);
}

bool chain::lift(frame &f, const insn &i) {
    if (!calculates(i) || f.opt.only_search || !(f.opt.lifted >> i.family & 1))
        return false;
    chain c(f);
    c.find_end(i);
    c.look_back();

    BasicBlock *end = f.new_block();
    c.begin = f.new_block();
    c.careful.push_back(f.new_block());
    c.loaded.push_back(nullptr);
    f.ir.CreateCondBr(f.ir.CreateLoad(f.ir.getInt1Ty(), f.ordinary), c.begin, c.careful[0],
                      llvm::MDBuilder(f.ir.getContext()).createLikelyBranchWeights());
    const u64 first = f.pc;
    for (bool quick : {true, false}) {
        c.quick = quick;
        c.segment = 0;
        c.lane_bits = c.operations = 0;
        f.ir.SetInsertPoint(quick ? c.begin : c.careful[0]);
        c.run(first);
        if (!f.ended)
            f.ir.CreateBr(end);
    }
    f.current = nullptr;
    if (f.ended)
        end->eraseFromParent();
    else
        f.ir.SetInsertPoint(end);
    return true;
}

// One of the two translations. Both must part the chain at the same places, so what decides on that may not ask which it is.
void chain::run(u64 at) {
    enum : u32 { most_operations = 32 };                 // whose tests are outstanding at one time
    f.ended = false;
    for (bool more = true; more; at = f.next) {
        const u64 previous = f.pc;
        insn i;
        decode(f.guest_bytes(at, 1), u32(f.source.length - (at - f.source.address)), f.opt.guest, &i);
        f.pc = at;
        f.next = at + i.length;
        f.address_bits = i.address_size;
        more = at != last;
        outcome done = outcome::translated;
        if (const u32 bits = calculates(i)) {
            if ((lane_bits && lane_bits != bits) || operations == most_operations)
                next_segment();
            f.current = this;
            done = f.lift_one(i);
            lane_bits = bits;
            operations++;
        } else if (transparent(i, lane_bits)) {
            f.current = this;
            if (makes_zero(i))
                f.set_xmm(i.operands[0].reg, llvm::Constant::getNullValue(f.xmm_type));
            else
                done = f.lift_one(i);
        } else {
            close();
            f.current = nullptr;                         // it may have ways of its own through it: no values, only slots
            BasicBlock *start = f.new_block();
            ir.CreateBr(start);
            ir.SetInsertPoint(start);
            done = f.lift_one(i);
            std::set<llvm::AllocaInst *> stored = stored_since(start);
            for (u32 n = 0; n < 16; n++)
                if (stored.count(f.slot[frame::slot_xmm + n]))
                    held[n] = nullptr;
            if (!f.ended && done == outcome::translated)
                open();
        }
        if (done == outcome::not_translated) {           // both end before it, and the frame comes to it by itself
            last = previous;
            f.next = at;
            f.pc = previous;
            break;
        }
        note(i);
        if (f.ended)
            return;
        if (more)
            f.came_from.emplace(f.next, f.pc);
    }
    close();
}

// segments

void chain::next_segment() {
    close();
    open();
}

std::set<llvm::AllocaInst *> chain::stored_since(BasicBlock *b) const {
    std::set<llvm::AllocaInst *> all;                    // blocks lie in the order they were made
    for (auto it = b->getIterator(); it != f.function->end(); ++it)
        for (llvm::Instruction &i : *it)
            if (auto *s = llvm::dyn_cast<llvm::StoreInst>(&i))
                if (auto *a = llvm::dyn_cast<llvm::AllocaInst>(s->getPointerOperand()))
                    all.insert(a);
    return all;
}

void chain::close() {
    if (!quick || !begin)
        return;
    pair_up();
    if (!tests.empty()) {
        BasicBlock *failed = f.new_block();
        llvm::MDNode *unlikely = llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights();
        const std::set<llvm::AllocaInst *> stored = stored_since(begin);
        static const u32 fields[] = {0, 1, 5, 6};        // of CR, those a call may change
        for (size_t t = 0; t < tests.size();) {
            Value *bad = nullptr;
            for (u32 n = 0; n < 4 && t < tests.size(); n++, t++) {
                Value *v = made(tests[t], fields[n]);
                bad = bad ? ir.CreateOr(bad, v) : v;
            }
            BasicBlock *good = f.new_block();
            ir.CreateCondBr(bad, failed, good, unlikely);
            ir.SetInsertPoint(good);
        }
        llvm::IRBuilder<> before(begin, begin->begin()), after(failed);
        for (llvm::AllocaInst *a : stored)
            after.CreateStore(before.CreateLoad(a->getAllocatedType(), a), a);
        after.CreateBr(careful[segment]);
        tests.clear();
    }
    begin = nullptr;
}

Value *chain::open(Value *v) {
    segment++;
    lane_bits = operations = 0;
    if (quick) {
        llvm::AllocaInst *a = nullptr;
        if (v) {
            BasicBlock &entry = f.function->getEntryBlock();
            a = llvm::IRBuilder<>(&entry, entry.begin()).CreateAlloca(v->getType());
            ir.CreateStore(v, a);
        }
        loaded.push_back(a);
        careful.push_back(f.new_block());
        begin = f.new_block();
        ir.CreateBr(begin);
        ir.SetInsertPoint(begin);
        return v;
    }
    if (v)
        ir.CreateStore(v, loaded[segment]);
    ir.CreateBr(careful[segment]);
    ir.SetInsertPoint(careful[segment]);
    return v ? ir.CreateLoad(v->getType(), loaded[segment]) : nullptr;
}

// values

Value *chain::xmm(u32 n) {
    if (!held[n])
        held[n] = ir.CreateLoad(f.xmm_type, f.slot[frame::slot_xmm + n]);
    return held[n];
}

void chain::set_xmm(u32 n, Value *v) {
    held[n] = f.as_xmm(v);
    ir.CreateStore(held[n], f.slot[frame::slot_xmm + n]);
}

// The value a word was made as, through whatever only moves lanes.
chain::place chain::origin(Value *v, u32 word) const {
    for (;;) {
        // LLVM counts lanes from the left on a big host and from the right on a little one
        auto from_left = [&](Value *vector, u32 k) {
            return f.opt.little ? llvm::cast<llvm::FixedVectorType>(vector->getType())->getNumElements() - 1 - k : k;
        };
        auto constant = [](Value *k) { return u32(llvm::cast<llvm::ConstantInt>(k)->getZExtValue()); };
        const u32 words = std::max(1u, v->getType()->getScalarSizeInBits() / 32);
        if (auto *c = llvm::dyn_cast<llvm::BitCastInst>(v)) {
            v = c->getOperand(0);
        } else if (auto *c = llvm::dyn_cast<llvm::ShuffleVectorInst>(v)) {
            if (v->getType()->getScalarSizeInBits() < 32)
                break;
            const u32 n = llvm::cast<llvm::FixedVectorType>(c->getOperand(0)->getType())->getNumElements();
            const int k = c->getMaskValue(from_left(v, word / words));
            if (k < 0)
                break;
            Value *of = c->getOperand(u32(k) < n ? 0 : 1);
            word = from_left(of, u32(k) % n) * words + word % words;
            v = of;
        } else if (auto *c = llvm::dyn_cast<llvm::InsertElementInst>(v)) {
            if (v->getType()->getScalarSizeInBits() < 32)
                break;
            if (from_left(v, constant(c->getOperand(2))) == word / words) {
                v = c->getOperand(1);
                word %= words;
            } else {
                v = c->getOperand(0);
            }
        } else if (auto *c = llvm::dyn_cast<llvm::ExtractElementInst>(v)) {
            if (v->getType()->getScalarSizeInBits() < 32)
                break;
            word += from_left(c->getVectorOperand(), constant(c->getIndexOperand())) * words;
            v = c->getVectorOperand();
        } else {
            break;
        }
    }
    if (alike.count(v))
        word %= v->getType()->getScalarSizeInBits() / 32;
    return {v, word};
}

chain::lane chain::lane_of(Value *v, u32 n, u32 bits) const {
    if (bits == 32)
        return {origin(v, n), bits};
    const place left = origin(v, 2 * n), right = origin(v, 2 * n + 1);
    return {left.v == right.v && left.word + 1 == right.word ? left : place{v, 2 * n}, bits};
}

std::vector<chain::lane> chain::lanes(Value *v) const {
    const u32 bits = v->getType()->getScalarSizeInBits(), count = u32(v->getType()->getPrimitiveSizeInBits()) / bits;
    std::vector<lane> all;
    for (u32 n = 0; n < count; n++)
        all.push_back(lane_of(v, n, bits));
    return all;
}

Value *chain::first(Value *v, u32 bits) {
    const bool vector = v->getType()->isVectorTy();
    const lane from = lane_of(v, vector && bits == 32 ? 1 : 0, bits);        // x86's lane 0 as frame::lane() has it
    if (bits == 64 && from.first.v->getType()->isDoubleTy())
        return from.first.v;
    if (bits == 32 && alike.count(from.first.v) && from.first.v->getType()->getScalarSizeInBits() == 32)
        return f.as(from.first.v, ir.getFloatTy());
    Value *&number = numbers[from];
    if (number)
        return number;
    if (bits == 64)
        return number = vector ? f.extract(f.as(v, ir.getDoubleTy()), 0) : ir.CreateBitCast(v, ir.getDoubleTy());
    if (!vector)
        return number = f.as(ir.CreateVectorSplat(4, v), ir.getFloatTy());
    v = f.as(v, ir.getFloatTy());
    return number = f.shuffle(v, v, {0, 0, 0, 0});
}

Value *chain::in_both(Value *number) {
    const lane from = lane_of(number, 0, 64);
    if (alike.count(from.first.v))
        return f.as(from.first.v, ir.getDoubleTy());
    Value *&pair = pairs[from];
    return pair ? pair : pair = ir.CreateVectorSplat(2, number);
}

// tests

bool chain::is_known(Value *v) const {
    std::vector<lane> all = lanes(v);
    return std::all_of(all.begin(), all.end(), [&](const lane &l) {
        auto *c = llvm::dyn_cast<llvm::Constant>(l.first.v);
        return known.count(l) || (c && c->isNullValue());
    });
}

void chain::shown(Value *v) {
    for (const lane &l : lanes(v))
        known.insert(l);
}

void chain::usable(Value *v, bool often_zero) {
    if (is_known(v))
        return;
    (often_zero ? zeros : operands)[shape_of(v)].push_back(v);
    shown(v);
}

void chain::product(Value *v) {
    products[shape_of(v)].push_back(v);
    shown(v);
}

void chain::quotient(Value *a, Value *b) {
    tests.push_back({a, b});
    shown(a);
    shown(b);
}

void chain::root(Value *v) {
    tests.push_back({v, nullptr});
    shown(v);
}

// Finds two for each test: a first operand may be zero, a second one may not. So the products are second ones, and where they
// are too few, operands that are not likely to be zero.
void chain::pair_up() {
    for (u32 s = 0; s < shapes; s++) {
        std::vector<Value *> &one = zeros[s], &other = products[s], &either = operands[s];
        for (Value *v : either)
            (other.size() < one.size() ? other : one).push_back(v);
        for (size_t n = 0; n < std::max(one.size(), other.size()); n++) {
            Value *b = n < other.size() ? other[n] : !other.empty() ? other[0] : not_zero[s];
            if (!b)
                b = llvm::ConstantFP::get(one[n]->getType(), 1.0);
            tests.push_back({n < one.size() ? one[n] : b, b});
        }
        if (!other.empty())
            not_zero[s] = other[0];
        one.clear();
        other.clear();
        either.clear();
    }
}

// The bit fe_flag of the instruction's answer, which is EQ of a field of CR.
Value *chain::made(const test &t, u32 field) {
    static const char *const names[shapes][2] = {{"xstsqrtdp ", "xstdivdp "}, {"xvtsqrtdp ", "xvtdivdp "},
                                                 {"xvtsqrtsp ", "xvtdivsp "}};
    llvm::CallInst *c = compared(ir, names[shape_of(t.a)][t.b != nullptr], field, false, t.a, t.b);
    return ir.CreateExtractValue(c, 2);
}

// All four bits are named, since it writes them all. One that raises flags in FPSCR stays where it is: before an access that
// faults they would be up too early.
llvm::CallInst *chain::compared(llvm::IRBuilder<> &ir, const std::string &name, u32 field, bool raises, Value *a, Value *b) {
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

}  // namespace p18
