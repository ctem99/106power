// What the frames of all guests share: a region, its boundary, the slots with the guest's registers, the fault map, the polls, the
// way from region to region and guest memory. A guest's own frame (lift.h: x86-64; ../arm64/frame.h: arm64) is made from it: it says
// what its registers are, decodes and lifts an instruction, and has its flags, its order of accesses and its exceptions.
//
// While IR is written, each guest register and each part of the flag record is a stack slot, read from the state block at
// the region's entry; LLVM turns the slots into values. finish() then looks, along all paths, which slots may have
// changed since the state block was last written, and
//   - at a boundary stores those,
//   - at a guest access names them as operands of its assembly, which writes the registers they are in into the map.
// Slots, by number: the guest's numbers, from `first_vector` on its vector registers of 128 bits. The numbers are those of the fault
// map too (memory.cpp).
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

#include "../order.h"
#include "../state.h"

namespace p18 {

enum class outcome { translated, not_translated };       // of a family

// What the options of every guest begin with.
struct region_options {
    bool little = false;                     // the host's byte order: big (ELFv1) or little (ELFv2)
    enum order order = order::barrier;       // how plain loads and stores keep the guest's order
    std::function<std::string(u64)> region;  // the name of the region at a guest address, "" when none is known: call_region
    // Whether a region that comes to this address ends before it, as another region begins there.
    std::function<bool(u64)> cut;
    // The targets of the indirect jumps, by the jump's address, as far as a frame found them. A region that begins between a
    // jump and the test of its index finds none by itself.
    std::map<u64, std::vector<u64>> *tables = nullptr;
    const std::set<u64> *places = nullptr;   // the addresses the code makes from its own, ends of tables whose length nothing says
    bool only_search = false;                // the function is not wanted, only what `first` and `tables` get; it is left unfinished
};

// What an access is to the order of accesses. fence: it has sync on both sides, or is one.
enum class effect { load, store, both, fence };

class region_frame {
public:
    using value = llvm::Value *;
    using values = llvm::ArrayRef<llvm::Value *>;

    llvm::IRBuilder<> ir;
    u64 pc = 0, next = 0;                    // the instruction, and the one after it

    llvm::ConstantInt *number(u32 bits, u64 v) { return ir.getIntN(bits, bits < 64 ? v & ((u64{1} << bits) - 1) : v); }

    // Guest memory: 8, 16, 32, 64 bits as a number, 128 as <2 x i64> like a vector register. No alignment is asked or tested.
    value guest_load(value at, u32 bits);
    // 128 bits that all processors see read at one time, `at` being a multiple of 16. The other one may be two of 64.
    value guest_load_whole(value at);
    void guest_store(value at, value v);
    // The barriers x86's order asks for are put before them where the option `order` has them; a family adds none.
    value guest_exchange(value at, value v); // locked, with full barriers, at any alignment; gives what was there
    // The same for every locked instruction (order.h): 8 to 64 bits, gives the old number. compare: `v` goes in when
    // `expected` is there; memory is written in either case, as x86 does.
    // `before` and `after`: the barriers, x86's when left out.
    value guest_update(value at, update how, value v, value expected = nullptr, const char *before = "sync\n", const char *after = "\n\tsync");
    value guest_compare_128(value at, value v, value expected, const char *before = "sync\n", const char *after = "\n\tsync");      // locked, <2 x i64>; `at` is a multiple of 16
    void guest_fence();                      // mfence
    void barrier(const char *instruction);   // sync, lwsync or isync by itself; accesses stay on their sides of it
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

    // Vector registers as values. as(): the same register as lanes of `bits`.
    value as(value v, llvm::Type *lane_type);
    value as_xmm(value v) { return ir.CreateBitCast(v, xmm_type); }
    u32 lane(u32 bits, u32 n) const;
    value extract(value v, u32 n) { return ir.CreateExtractElement(v, lane(v->getType()->getScalarSizeInBits(), n)); }
    value insert(value v, value x, u32 n) { return ir.CreateInsertElement(v, x, lane(v->getType()->getScalarSizeInBits(), n)); }
    value shuffle(value a, value b, llvm::ArrayRef<int> mask);     // mask in the guest's lanes: 0 to n-1 of a, n to 2n-1 of b

    // An instruction of the host that answers in a field of CR, the bits of which are given as {i1, i1, i1, i1}; `raises`:
    // it may raise flags in FPSCR.
    static llvm::CallInst *compared(llvm::IRBuilder<> &ir, const std::string &name, u32 field, bool raises, value a, value b);

    // Fields of the state block that are no slots; written after the last access, like a register.
    value field(u64 at, llvm::Type *type);
    void set_field(u64 at, value v);
    value field(value at, llvm::Type *type);         // the same at an offset known only when it runs: x87's st(i)
    void set_field(value at, value v);

    // Control. Each of these ends the instruction and its block.
    void jump(u64 target);
    void branch(value taken, u64 target);    // else to the next instruction
    void leave(value target);                // an address known only when it runs, or outside
    void jump(value target, llvm::ArrayRef<u64> known);            // the same; `known`: addresses, each once, that stay in the region
    // The targets of the indirect jump at pc: those found now, or the more that a frame has found before (region_options::tables).
    std::vector<u64> known_targets(std::vector<u64> found) const;
    llvm::BasicBlock *new_block() { return llvm::BasicBlock::Create(ir.getContext(), "", function); }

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
    std::vector<std::pair<u64, u32>> untranslated;       // address and family of what no family did
    std::set<u64> code_pages;                            // the pages of 4096 bytes with instructions of the region
    llvm::Function *function;

protected:
    enum : u32 { most_slots = 96, most_of_flags = 9, mapped_numbers = 12 };

    // What a guest is. `slot` has an entry for each number of a slot, null where there is none.
    struct guest_registers {
        u32 first_flag, first_vector;                    // the flag record: four slots, its kind first
        u64 pc;                                          // where the state block has the instruction's address
    };
    region_frame(llvm::Module &module, const region_options &opt, const guest_registers &r, const std::string &name, const code &c);
    ~region_frame() = default;
    void make(u64 entry);                                // to be called by the guest's frame when it is made

    virtual u64 slot_offset(u32 n) const = 0;            // in the state block
    virtual void make_slots() = 0;                       // fills `slot` and, for what it makes of the flags, `of_flags`
    virtual void fill() = 0;                             // all of them from the state block: reload()
    virtual void read_instruction(u64 at) = 0;           // sets `next` and keeps the instruction
    // Lifts what was read. False when it is not translated, without IR written; `family` is what lacks then.
    virtual bool lift_instruction(u32 *family) = 0;
    virtual void put_barriers() = 0;                     // those that the order of plain accesses asks for: into `accesses`

    struct pending_access {
        llvm::CallInst *call;
        std::string text, constraints, clobbers;
        u32 labels;
        u64 pc;
        effect what;
    };
    const region_options &shared;
    const guest_registers layout;
    llvm::Module &module;
    code source;
    llvm::Type *xmm_type;
    llvm::Value *block_of_state, *poll_page;
    std::vector<llvm::AllocaInst *> slot, of_flags;
    std::map<u64, llvm::BasicBlock *> blocks;
    std::map<u64, u64> came_from;            // for each instruction the one before it
    std::vector<u64> waiting;
    std::vector<pending_access> accesses;
    std::map<const llvm::Instruction *, effect> effects;      // calls of routines that are more than `both`
    std::vector<llvm::CallInst *> boundaries, reloads;
    std::map<const llvm::BasicBlock *, llvm::BasicBlock *> stopped;       // where a poll leaves the region: the block it goes on to else
    std::map<const llvm::Instruction *, u32> settles;         // with what settle() was told
    llvm::FunctionCallee boundary_mark, reload_mark, settle_mark;
    bool ended = false;

    value slot_from_state(u32 n);
    void slot_to_state(u32 n);
    void slots_from_state();
    void reload() { reloads.push_back(ir.CreateCall(reload_mark)); }
    value halves(value v);
    value wide(value v);
    llvm::BasicBlock *block(u64 at);
    void drop_stack(value to);
    void poll(value to);
    llvm::BasicBlock *turn(u64 to);
    value region_at(value at);
    void boundary() { boundaries.push_back(ir.CreateCall(boundary_mark)); }
    // Runs the region at `target` by a host call and goes on at `next` when the guest comes back there. When it comes back
    // elsewhere, at `at`, `still` says whether the called code has only jumped and will yet return.
    void call_region(value target, llvm::function_ref<value(value at)> still);
    value update_aligned(value at, update how, value v, value expected, const char *before = "sync\n", const char *after = "\n\tsync");
    value found(value same, value expected, llvm::function_ref<value()> other);
    void finish();
    using asked = std::bitset<most_slots + most_of_flags>;    // the slots, and of_flags
    std::map<const llvm::BasicBlock *, asked> asked_later();
    std::string map_entry(u32 label, u64 at, const std::vector<std::pair<u32, std::string>> &registers) const;
};

}  // namespace p18
