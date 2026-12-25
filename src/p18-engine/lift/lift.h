// What a family of instructions (lift/<family>.cpp) is given to turn a decoded instruction into LLVM IR.
//
// A family is one function, lift_<family>(frame &f, const insn &i), entered in the frame by its name in
// decode/families.inc. It returns not_translated BEFORE it has written any IR when it does not do the instruction (the
// frame stops the program if it has), else it writes the whole instruction through `f` and returns translated.
//
// The rules:
//   1. Order: read registers and memory first, make every guest access, and write registers and flags after the last
//      one. A fault in an access then shows the state before the instruction, which is what x86 gives. An instruction
//      that x86 leaves half done (rep movs) writes its registers after each element.
//   2. Guest memory only by guest_load, guest_store, guest_update and guest_exchange, or by access() for assembly of a
//      family's own (its byte order by reversed()). Never an LLVM load or store on a guest address.
//   3. A number of a lane never stands in a family: lane(bits, n) gives LLVM's number of x86's lane n, shuffle() takes a
//      mask in x86's numbers. Lane 0 is the least significant one.
//   4. Values have the width of the operand (i8 to i64), addresses are i64, an XMM register is <2 x i64>.
//   5. Flags: one set_ call for each instruction that changes flags. A flag nobody reads costs nothing.
//   6. A branch inside an instruction is made with new_block() and ir; registers and flags may be written on either side,
//      and what one side does not write keeps its value there. Loops are made the same way.
//   7. What is long or rare goes into a routine: a C++ function in routines/ (its head says how), called by call() when
//      it works on values alone, by call_with_state() when it reads or changes the state block or a guest address.
//      What has to be one for the whole program (a lock) belongs to the runtime: every object has its own copy of them.
//   8. The frame raises #UD and #GP for what the decoder refuses; every form with `lock` goes to lift_atomics. A trap the
//      instruction itself decides on (alignment, division) is trap_if() before anything is written; it ends with every
//      register as it was.
//
// lift/moves.cpp is an example for numbers, bench/probe.cpp for flags, conditions, XMM registers and x87 fields,
// lift/control.cpp for control. A family is held against captured processor states by tools/p18-engine/family.sh; it needs
// nothing of another family.
#pragma once
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InlineAsm.h>
#include <llvm/IR/Module.h>

#include <bitset>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "insn.h"
#include "order.h"
#include "state.h"

namespace p18 {

enum class outcome { translated, not_translated };

struct options {
    bool little = false;                     // the host's byte order: big (ELFv1) or little (ELFv2)
    mode guest = mode_64;
    enum order order = order::barrier;       // how plain loads and stores keep x86's order
    u32 lifted = ~0u;                        // a bit for each family; those not set are "not translated"
    // Asked before the family: for tests of the frame, and for who looks at every instruction and returns not_translated.
    std::function<outcome(class frame &, const insn &)> first;
    std::function<std::string(u64)> region;  // the name of the region at a guest address, "" when none is known: call_region
    // Whether a region that comes to this address ends before it, as another region begins there.
    std::function<bool(u64)> cut;
    // The targets of the indirect jumps, by the jump's address, as far as a frame found them. A region that begins between a
    // jump and the test of its index finds none by itself.
    std::map<u64, std::vector<u64>> *tables = nullptr;
    const std::set<u64> *places = nullptr;   // the addresses the code makes from its own, ends of tables whose length nothing says
    bool only_search = false;                // the function is not wanted, only what `first` and `tables` get; it is left unfinished
};

enum class flag { cf, pf, af, zf, sf, of };

// What an access is to the order of accesses. fence: it has sync on both sides, or is one.
enum class effect { load, store, both, fence };

class chain;

class frame {
public:
    using value = llvm::Value *;
    using values = llvm::ArrayRef<llvm::Value *>;

    llvm::IRBuilder<> ir;
    const options &opt;
    u64 pc = 0, next = 0;                    // the instruction, and the one after it

    // Operands. read: a register, memory (loaded) or an immediate, as wide as the operand says. write: a register by
    // x86's rule (32 bits clear the upper half, 8 and 16 bits keep the rest) or memory.
    // An immediate has the size of its encoding: give read() the operand's size in `bits` where it may be shorter.
    value read(const operand &o);
    value read(const operand &o, u32 bits);  // the same cut to, or filled with the sign up to, `bits`
    void write(const operand &o, value v);
    value gpr(u32 n, u32 bits = 64, bool high = false);
    void set_gpr(u32 n, value v, bool high = false);
    llvm::ConstantInt *number(u32 bits, u64 v) { return ir.getIntN(bits, bits < 64 ? v & ((u64{1} << bits) - 1) : v); }

    // The address of a memory operand; `sp_moved` is added to RSP where the operand uses it (pop to memory).
    value address(const operand &o, s64 sp_moved = 0);
    value offset(const operand &o, s64 sp_moved = 0);   // without the segment's base: lea

    // Guest memory: 8, 16, 32, 64 bits as a number, 128 as <2 x i64> like an XMM register. No alignment is asked or tested.
    value guest_load(value at, u32 bits);
    // 128 bits that all processors see read at one time, `at` being a multiple of 16. The other one may be two of 64.
    value guest_load_whole(value at);
    void guest_store(value at, value v);
    // The barriers x86's order asks for are put before them where the option `order` has them; a family adds none.
    value guest_exchange(value at, value v); // locked, with full barriers, at any alignment; gives what was there
    // The same for every locked instruction (order.h): 8 to 64 bits, gives the old number. compare: `v` goes in when
    // `expected` is there; memory is written in either case, as x86 does.
    value guest_update(value at, update how, value v, value expected = nullptr);
    value guest_compare_128(value at, value v, value expected);      // locked, <2 x i64>; `at` is a multiple of 16
    void guest_fence();                      // mfence
    // Assembly with one or more guest accesses: the faulting instructions carry the labels 1:, 2: ... `labels`.
    // `clobbers` such as "~{cr0}"; memory is always one. Constraints as LLVM writes them: "=&r,r,^wa", VSRs being ^wa.
    // The order between several accesses of one text is the family's to keep; `what` orders the whole against others.
    value access(const std::string &text, const std::string &constraints, const std::string &clobbers, llvm::Type *type,
                 values operands, u32 labels = 1, effect what = effect::both);
    // Before a loop with accesses: what has changed and gets no register in the fault map goes into the state block here, once,
    // and not at the accesses. `writes`: the general registers the loop writes, a bit for each.
    void settle(u32 writes);
    value reversed(value v);                 // a number as it lies in guest memory: turned on a big host, itself on a little one
    value test_aligned(value at, u32 bytes); // i1: `at` is a multiple of `bytes`

    // The stack: `sp` is the pointer to use, the new one is given back and stays to be written by set_sp.
    value sp();
    void set_sp(value v);
    value moved_sp(value sp, s64 by);

    // XMM registers. as(): the same register as lanes of `bits`.
    value xmm(u32 n);
    void set_xmm(u32 n, value v);
    value as(value v, llvm::Type *lane_type);
    value as_xmm(value v) { return ir.CreateBitCast(v, xmm_type); }
    u32 lane(u32 bits, u32 n) const;
    value extract(value v, u32 n) { return ir.CreateExtractElement(v, lane(v->getType()->getScalarSizeInBits(), n)); }
    value insert(value v, value x, u32 n) { return ir.CreateInsertElement(v, x, lane(v->getType()->getScalarSizeInBits(), n)); }
    value shuffle(value a, value b, llvm::ArrayRef<int> mask);     // mask in x86's lanes: 0 to n-1 of a, n to 2n-1 of b

    // Flags. condition(): by x86's condition number, 0 (o) to 15 (g).
    value read_flag(flag which);
    value condition(u32 n);
    void set_flags_add(value a, value b, value result, value carry = nullptr);
    void set_flags_sub(value a, value b, value result, value borrow = nullptr);
    void set_flags_result(value result, value cf, value af, value of);         // ZF SF PF by the result; null keeps a flag
    void set_flags_logic(value result);                                        // CF, OF and AF are 0
    void set_flag(flag which, value v);                                        // that one, the others stay
    value eflags();                                                            // i64, all of it
    void set_eflags(value v, u64 mask);                                        // the bits of `mask`

    // Other fields of the state block (mxcsr, x87, bases); written after the last access, like a register.
    value field(u64 at, llvm::Type *type);
    void set_field(u64 at, value v);
    value field(value at, llvm::Type *type);         // the same at an offset known only when it runs: x87's st(i)
    void set_field(value at, value v);

    // Control. Each of these but trap_if ends the instruction and its block.
    void jump(u64 target);
    void branch(value taken, u64 target);    // else to the next instruction
    void leave(value target);                // an address known only when it runs, or outside
    void jump(value target, llvm::ArrayRef<u64> known);            // the same; `known`: addresses, each once, that stay in the region
    // A call whose return address, `next`, is on the guest's stack, set_sp done; `sp`: the pointer before that. Runs the
    // region at `target` by a host call and goes on at `next` when the guest comes back there.
    void call_region(value target, value sp);
    void trap(u32 vector, u64 error = 0, bool after = false);      // an x86 exception; after: RIP is the next instruction's
    void trap_if(value when, u32 vector, u64 error = 0);           // goes on in a new block when it is not so
    llvm::BasicBlock *new_block() { return llvm::BasicBlock::Create(ir.getContext(), "", function); }

    // What lies before an instruction, on the first way the frame came to it: the instruction and its address; false at the
    // entry. Good for guesses only: there may be other ways.
    bool before(u64 at, u64 *from, insn *i) const;
    const u8 *guest_bytes(u64 at, u64 count) const;      // of the program's file as far as the frame has it, else null
    bool holds_code(u64 at) const;

    value call(const char *routine, llvm::Type *type, values arguments);
    value call_with_state(const char *routine, llvm::Type *type, values arguments, bool changes_state);

    // The frame's own: makes one region. Families do not use what follows.
    struct code {
        const u8 *bytes;
        u32 length;
        u64 address;
        u64 first = 0, end = ~u64{0};                    // instructions lie only from here to there; the rest is data
    };
    frame(llvm::Module &module, const options &opt, const std::string &name, const code &c, u64 entry);
    void look_at_mode();                                 // MXCSR may have another mode now: chain.h
    chain *current = nullptr;                            // the chain the instruction being lifted is translated for
    std::vector<std::pair<u64, u32>> untranslated;       // address and family of what no family did
    std::set<u64> code_pages;                            // the pages of 4096 bytes with instructions of the region
    llvm::Function *function;

private:
    friend class chain;
    enum : u32 { slot_flags = 16, slot_xmm = 32, slots = 48, mapped_numbers = 12 };
    struct pending_access {
        llvm::CallInst *call;
        std::string text, constraints, clobbers;
        u32 labels;
        u64 pc;
        effect what;
    };
    llvm::Module &module;
    code source;
    llvm::Type *xmm_type;
    llvm::Value *block_of_state, *poll_page;
    llvm::AllocaInst *slot[slots] = {};      // gpr 0-15; flag_kind, _result, _operand, _bits, other_flags 16-20; xmm 32-47
    llvm::AllocaInst *one_flag[6], *less, *less_equal, *below_equal;
    llvm::AllocaInst *ordinary;              // i1: MXCSR is in its ordinary mode
    std::map<u64, llvm::BasicBlock *> blocks;
    std::map<u64, u64> came_from;            // for each instruction the one before it: before()
    std::vector<u64> waiting;
    std::vector<pending_access> accesses;
    std::map<const llvm::Instruction *, effect> effects;      // calls of routines that are more than `both`
    std::vector<llvm::CallInst *> boundaries, reloads;
    std::map<const llvm::BasicBlock *, llvm::BasicBlock *> stopped;       // where a poll leaves the region: the block it goes on to else
    std::map<const llvm::Instruction *, u32> settles;         // with what settle() was told
    llvm::FunctionCallee boundary_mark, reload_mark, settle_mark;
    bool ended = false;
    u32 address_bits = 64;                   // of the instruction being lifted

    static u64 slot_offset(u32 n);
    value slot_from_state(u32 n);
    void slot_to_state(u32 n);
    value halves(value v);
    void spread_flags(value word);
    void derive_flags();
    void set_record(u64 kind, u32 bits, value result, value operand, value word);
    value wide(value v);
    llvm::BasicBlock *block(u64 at);
    void drop_stack(value to);
    void poll(value to);
    llvm::BasicBlock *turn(u64 to);
    value region_at(value at);
    void boundary() { boundaries.push_back(ir.CreateCall(boundary_mark)); }
    value update_aligned(value at, update how, value v, value expected);
    value found(value same, value expected, llvm::function_ref<value()> other);
    void fill();
    outcome lift_one(const insn &i);
    void put_barriers();
    void finish();
    using asked = std::bitset<slots + 9>;    // the slots, and what is made of the flags' ones: one_flag, less, less_equal, below_equal
    std::map<const llvm::BasicBlock *, asked> asked_later();
    std::string map_entry(u32 label, u64 at, const std::vector<std::pair<u32, std::string>> &registers) const;
};

#define FAMILY(name) outcome lift_##name(frame &f, const insn &i);
#include "families.inc"
#undef FAMILY

}  // namespace p18
