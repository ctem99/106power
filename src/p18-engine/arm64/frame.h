// The frame of arm64 code, what a family of its instructions (arm64/<family>.cpp) is given to turn a decoded instruction into LLVM
// IR. ../lift/region.h has what it shares with x86-64, and ../lift/lift.h the rules for a family, which hold here too:
//   - a family returns not_translated before it has written any IR, else it writes the whole instruction;
//   - registers and memory are read first, then every guest access is made, and registers and flags are written after the last one;
//   - guest memory is reached by guest_load and its kin only, a lane of a vector is counted by lane().
// Differences: a register of 32 bits is written by clearing the upper half and there are no smaller parts; the order of plain
// accesses is weak, as POWER8's is, so none gets a barrier, and the family gives the ordered ones theirs (atomics.cpp).
#pragma once
#include <array>

#include "../lift/region.h"
#include "exact.h"
#include "insn.h"
#include "state.h"

namespace p18::arm64 {

struct options : region_options {
    u32 lifted = ~0u;                        // a bit for each family; those not set are "not translated"
    std::function<void(class frame &, const insn &)> first;          // looks at each instruction before it is lifted
};

enum class flag { v, c, z, n };              // in the order of NZCV, the lowest first

class frame : public region_frame {
public:
    const options &opt;

    // Registers. n: 0 to 30, sp, or zero, which reads as 0 and is not written.
    value x(u32 n, u32 bits = 64);
    void set_x(u32 n, value v);              // 32 bits clear the upper half
    value v(u32 n) { return ir.CreateLoad(xmm_type, slot[slot_v + n]); }
    void set_v(u32 n, value x) { ir.CreateStore(as_xmm(x), slot[slot_v + n]), facts[n] = {}; }

    // Floating point (exact.h). A run of instructions that look at FPCR is translated twice (run.cpp): quickly, for the ordinary mode,
    // and carefully, where each is a call of p18_arm64_exact. `careful` says which is being written.
    bool careful = false;
    void look_at_mode();                     // after what may have written FPCR
    value exact_number(const exact::request &r) { return call_with_state("p18_arm64_exact", ir.getInt64Ty(), {number(64, pack(r))}, false); }
    value exact_vector(const exact::request &r);         // the same for one that writes rd: its new value, which is set too

    // What is known of a vector register, until it is written or several ways meet.
    struct fact {
        u32 quiet = 0;                       // a bit for each width of lanes, by log2 of the bytes: none of them is a signaling NaN
        value all = nullptr;                 // <4 x float>: the lowest lane, in all lanes
    };
    std::array<fact, 32> facts;

    // For the forms of registers: lanes as they are taken and given
    value lanes(u32 r, u32 bits) { return as(v(r), ir.getIntNTy(bits)); }
    value nothing(u32 bits) { return llvm::Constant::getNullValue(llvm::FixedVectorType::get(ir.getIntNTy(bits), 128 / bits)); }
    value every(u32 bits, u64 v) { return llvm::ConstantInt::get(llvm::FixedVectorType::get(ir.getIntNTy(bits), 128 / bits), bits < 64 ? v & ((u64{1} << bits) - 1) : v); }
    value repeated(value v, u32 n) { return shuffle(v, v, std::vector<int>(128 / v->getType()->getScalarSizeInBits(), int(n))); }
    value lower(value v) { return shuffle(as_xmm(v), nothing(64), {0, 2}); }        // the upper half cleared
    value lowest(value v);                   // all but the lowest lane cleared
    // The register with what the instruction does not look at like what it does, so that nothing else raises a flag.
    value taken(const insn &i, value v, u32 bits) { return as(i.scalar ? repeated(as(v, ir.getIntNTy(bits)), 0) : i.whole ? v : repeated(as_xmm(v), 0), ir.getIntNTy(bits)); }
    value given(const insn &i, value v) { return i.scalar ? lowest(v) : i.whole ? v : lower(v); }
    void raise_saturation(value mask);       // FPSR's QC where a lane is all ones

    // The second operand of a number instruction: rm shifted or extended, or the immediate, i.size bits.
    value second(const insn &i);
    value extended(value x, u32 how, u32 bits);          // from extension's size to `bits`

    // The address of an access; `written`: the base register as it is afterwards, null when it stays. set_x(i.rn) comes last.
    value address(const insn &i, value *written);

    value without_signature(value v);        // xpaci, xpacd: the pointer as it was before it was signed

    // Flags. condition: by arm64's number, 14 and 15 always true.
    value read_flag(flag which) { return ir.CreateLoad(ir.getInt1Ty(), one_flag[u32(which)]); }
    value condition(u32 n);
    void set_flags_add(value a, value b, value result, value carry = nullptr);
    void set_flags_sub(value a, value b, value result, value borrow = nullptr);
    void set_flags_logic(value result);
    void set_flags_floats(llvm::CallInst *cr, value a, value b, u32 bits);         // cr: compared()'s; a and b: the numbers' bits
    value nzcv();                            // i64, at their places
    void set_nzcv(value word);
    // The flags of a - b or a + b where `when` is, else those of `other`, as NZCV's four bits.
    void set_flags_if(value when, value a, value b, bool add, u32 other);

    // Accesses two registers make at once: 128 bits in one for all processors where the address is a multiple of 16 (ARM B2.2.1.1),
    // but not where the base is the stack's or the frame's pointer, whose memory a thread has for itself.
    std::pair<value, value> load_two(value at, bool whole);
    void store_two(value at, value first, value second, bool whole);

    // Atomic instructions, with the barriers of `order` (ordering). The same as region.h's, but for those.
    void before(u32 order, bool loads);      // `loads`: the instruction reads memory
    void after(u32 order);
    value atomic(value at, update how, value v, value expected, u32 order);
    value compare_two(value at, value v, value expected, u32 order);          // <2 x i64>, `at` a multiple of 16
    value exclusive_key(value at, u32 bytes);            // for state::exclusive
    value exclusive() { return ir.CreateLoad(ir.getInt64Ty(), slot[slot_exclusive]); }
    void set_exclusive(value key) { ir.CreateStore(key, slot[slot_exclusive]); }

    // Control, beside region.h's. A call: x30 has `next` already.
    void call_region(value target);
    void trap(arm64::trap what, u64 number = 0);
    void trap_if(value when, arm64::trap what);
    void system_call(u64 number);
    void end_with(const char *routine, u64 at, llvm::ArrayRef<value> arguments);      // the routine says where to go on

    // What lies before an instruction, on the first way the frame came to it; false at the entry. Good for guesses only.
    bool before(u64 at, u64 *from, insn *i) const;

    frame(llvm::Module &module, const options &opt, const std::string &name, const code &c, u64 entry);

private:
    enum : u32 { slot_flags = 32, slot_exclusive = 36, slot_v = 64, slots = 96 };       // x 0-31; flag_kind, _result, _operand, _bits 32-35
    llvm::AllocaInst *one_flag[4], *less, *less_equal, *higher, *ordinary;
    insn instruction;

    u64 slot_offset(u32 n) const override;
    void make_slots() override;
    void fill() override;
    void read_instruction(u64 at) override;
    bool lift_instruction(u32 *family) override;
    bool lift_one(const insn &i);
    bool may_lie_in(const insn &i) const;    // a run
    void run();
    void put_barriers() override {}          // the families do it
    void write_flags(value n, value z, value c, value v);
    void derive_flags();
    void set_record(u64 kind, u32 bits, value result, value operand, value word);
    value flag_word();
};

inline bool calls_register(const insn &i) { return i.op == op_blr || i.op == op_blraa || i.op == op_blraaz || i.op == op_blrab || i.op == op_blrabz; }

outcome lift_integer(frame &f, const insn &i);
outcome lift_branches(frame &f, const insn &i);
outcome lift_loads(frame &f, const insn &i);
outcome lift_atomics(frame &f, const insn &i);
outcome lift_system(frame &f, const insn &i);
outcome lift_structures(frame &f, const insn &i);
outcome lift_vectors(frame &f, const insn &i);
outcome lift_floats(frame &f, const insn &i);           // also the floating point among the family `vectors`

bool is_floating(const insn &i);                         // of `floats` and `vectors`: not one that lift_vectors does by itself
bool by_mode(const insn &i);                             // it looks at FPCR, or raises FPSR's flags of floating point

}  // namespace p18::arm64
