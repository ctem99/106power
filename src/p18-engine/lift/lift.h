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
#include "insn.h"
#include "region.h"

namespace p18 {

enum class outcome { translated, not_translated };

struct options : region_options {
    mode guest = mode_64;
    u32 lifted = ~0u;                        // a bit for each family; those not set are "not translated"
    // Asked before the family: for tests of the frame, and for who looks at every instruction and returns not_translated.
    std::function<outcome(class frame &, const insn &)> first;
};

enum class flag { cf, pf, af, zf, sf, of };

class chain;

class frame : public region_frame {
public:
    const options &opt;

    // Operands. read: a register, memory (loaded) or an immediate, as wide as the operand says. write: a register by
    // x86's rule (32 bits clear the upper half, 8 and 16 bits keep the rest) or memory.
    // An immediate has the size of its encoding: give read() the operand's size in `bits` where it may be shorter.
    value read(const operand &o);
    value read(const operand &o, u32 bits);  // the same cut to, or filled with the sign up to, `bits`
    void write(const operand &o, value v);
    value gpr(u32 n, u32 bits = 64, bool high = false);
    void set_gpr(u32 n, value v, bool high = false);

    // The address of a memory operand; `sp_moved` is added to RSP where the operand uses it (pop to memory).
    value address(const operand &o, s64 sp_moved = 0);
    value offset(const operand &o, s64 sp_moved = 0);   // without the segment's base: lea

    // The stack: `sp` is the pointer to use, the new one is given back and stays to be written by set_sp.
    value sp();
    void set_sp(value v);
    value moved_sp(value sp, s64 by);

    value xmm(u32 n);
    void set_xmm(u32 n, value v);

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

    // Control, beside region.h's: a call whose return address, `next`, is on the guest's stack, set_sp done; `sp`: the pointer
    // before that. Runs the region at `target` by a host call and goes on at `next` when the guest comes back there.
    void call_region(value target, value sp);
    void trap(u32 vector, u64 error = 0, bool after = false);      // an x86 exception; after: RIP is the next instruction's
    void trap_if(value when, u32 vector, u64 error = 0);           // goes on in a new block when it is not so

    // What lies before an instruction, on the first way the frame came to it: the instruction and its address; false at the
    // entry. Good for guesses only: there may be other ways.
    bool before(u64 at, u64 *from, insn *i) const;

    // The frame's own: makes one region. Families do not use what follows.
    frame(llvm::Module &module, const options &opt, const std::string &name, const code &c, u64 entry);
    void look_at_mode();                                 // MXCSR may have another mode now: chain.h
    chain *current = nullptr;                            // the chain the instruction being lifted is translated for

private:
    friend class chain;
    enum : u32 { slot_flags = 16, slot_xmm = 32, slots = 48 };     // gpr 0-15; flag_kind, _result, _operand, _bits, other_flags 16-20; xmm 32-47
    llvm::AllocaInst *one_flag[6], *less, *less_equal, *below_equal;
    llvm::AllocaInst *ordinary;              // i1: MXCSR is in its ordinary mode
    insn instruction;                        // the one being lifted
    u32 address_bits = 64;                   // of it

    u64 slot_offset(u32 n) const override;
    void make_slots() override;
    void fill() override;
    void read_instruction(u64 at) override;
    bool lift_instruction(u32 *family) override;
    void put_barriers() override;
    void spread_flags(value word);
    void derive_flags();
    void set_record(u64 kind, u32 bits, value result, value operand, value word);
    outcome lift_one(const insn &i);
};

#define FAMILY(name) outcome lift_##name(frame &f, const insn &i);
#include "families.inc"
#undef FAMILY

}  // namespace p18
