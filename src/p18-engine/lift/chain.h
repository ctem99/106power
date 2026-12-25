// A chain: instructions of floating point one after another, with what lies between them, translated twice: quickly, with as
// few tests as can be, and carefully, each by itself with every test. The program runs the quick translation when MXCSR is in
// its ordinary mode (routines/sse_fp.h), and goes over to the careful one where a test says that something is not as usual.
//
// Why that gives the same. In the ordinary mode an operation of POWER8 raises the flags that x86's raises but for DE and UE,
// and its result is x86's but for the sign of a new NaN. So all that can be missing while tests are outstanding is DE, UE and
// a sign, and none of them changes what the later operations raise in FPSCR. When the careful translation then does the same
// operations again, it raises the same flags, which stay up, and those that were missing. Hence the rules:
//   1. No operation is done quickly unless the mode was found ordinary: FPSCR would get flags that x86 does not raise.
//   2. Tests may be outstanding only over instructions that do nothing but change registers and flags, and whose results
//      take the sign of a NaN nowhere but to the same place of another lane: the operations themselves, moves and shuffles
//      of whole lanes, integer instructions between registers. Before every other (an access, a call, a trap, logic on lanes,
//      an operation on lanes of another width, a jump) all tests are made, so a fault finds the state x86 has. Such
//      instructions part the chain into segments. When a test fails, the registers are put back as they were where the
//      segment began, and the careful translation goes on from there; so it repeats no access.
//   3. A test is left out when an earlier one of the chain, or the operation it came from, shows of the same lane that it is
//      zero or a normal number: the quick translation is one way without loops or side entries.
// The tests are POWER8's own for software division and square root: one instruction for two operands (ISA PDF p. 509, 510,
// 607 to 609). They pass a first operand that is zero or normal, and a second one that is normal; of either the exponents
// near the ends of the range are refused too, and exponents as far apart as the whole range. That is no harm: the careful
// translation is always right.
#pragma once
#include <array>
#include <map>
#include <set>
#include <tuple>

#include "lift.h"

namespace p18 {

class chain {
public:
    // When a chain begins with `i`, translates it whole, leaves the frame at its last instruction, and gives true.
    static bool lift(frame &f, const insn &i);

    bool quick = true;                                   // which of the two translations is being written

    // For an instruction that calculates and loads its operand: after close() no test is outstanding, and with open() a new
    // segment begins; it gives the loaded value as the rest of the instruction has to use it.
    void close();
    llvm::Value *open(llvm::Value *loaded = nullptr);
    void next_segment();                                 // both

    // Lane 0 of a register, or of what was loaded for it, as the quick translation calculates with it: a double, or a float
    // in all four lanes. in_both: a double in both lanes.
    llvm::Value *first(llvm::Value *v, u32 bits);
    llvm::Value *in_both(llvm::Value *number);
    void all_alike(llvm::Value *v) { alike.insert(v); }  // all lanes of this result are the same

    // What must be so if the quick translation is to stand. The values are of type double, <2 x double> or <4 x float>.
    void usable(llvm::Value *v, bool often_zero);        // each lane is zero or normal
    void product(llvm::Value *v);                        // each lane is normal and not zero, so none was tiny
    void quotient(llvm::Value *a, llvm::Value *b);       // a / b is zero or normal, and so are a and b
    void root(llvm::Value *v);                           // each lane is normal and has no sign
    void shown(llvm::Value *v);                          // the operation it comes from shows that it is usable
    bool often_zero(const operand &o) const { return o.kind == memory || fresh[o.reg]; }     // a guess

    // The XMM registers of the frame, for it: they are kept as values here, so that a value is known when it comes again.
    llvm::Value *xmm(u32 n);
    void set_xmm(u32 n, llvm::Value *v);

    // An instruction of the host that answers in a field of CR, the bits of which are given as {i1, i1, i1, i1}; `raises`:
    // it may raise flags in FPSCR.
    static llvm::CallInst *compared(llvm::IRBuilder<> &ir, const std::string &name, u32 field, bool raises, llvm::Value *a,
                                    llvm::Value *b);

private:
    enum shape { one_double, two_doubles, four_floats, shapes };
    struct place {                                       // a word of a value, counted from the left
        llvm::Value *v;
        u32 word;
        bool operator<(const place &o) const { return std::tie(v, word) < std::tie(o.v, o.word); }
    };
    using lane = std::pair<place, u32>;                  // its first word and its bits
    struct test {
        llvm::Value *a, *b;                              // b null: of a square root
    };

    frame &f;
    llvm::IRBuilder<> &ir;
    u64 last;                                            // the chain's last instruction

    std::vector<llvm::BasicBlock *> careful;             // where the careful translation begins each segment
    std::vector<llvm::AllocaInst *> loaded;              // what was loaded right before it, or null
    size_t segment = 0;                                  // the one being written
    llvm::BasicBlock *begin = nullptr;                   // where the quick translation of it begins
    u32 lane_bits = 0;                                   // of its operations; 0 before the first
    u32 operations = 0;

    std::array<llvm::Value *, 16> held = {};
    std::array<bool, 16> fresh = {};                     // loaded or calculated just now, so it may well be zero
    std::map<lane, llvm::Value *> numbers, pairs;        // first(), in_both()
    std::set<llvm::Value *> alike;
    std::set<lane> known;                                // zero or normal: by a test that is made or outstanding, or by itself
    std::vector<llvm::Value *> operands[shapes], zeros[shapes], products[shapes];    // zeros: operands often zero
    llvm::Value *not_zero[shapes] = {};                  // one that has passed as a second operand
    std::vector<test> tests;

    chain(frame &f) : f(f), ir(f.ir), last(f.pc) {}
    void find_end(const insn &i);
    void look_back();
    void note(const insn &i);
    void run(u64 at);
    void pair_up();
    llvm::Value *made(const test &t, u32 field);
    place origin(llvm::Value *v, u32 word) const;
    lane lane_of(llvm::Value *v, u32 n, u32 bits) const;           // the n-th from the left
    std::vector<lane> lanes(llvm::Value *v) const;
    bool is_known(llvm::Value *v) const;
    shape shape_of(llvm::Value *v) const {
        const llvm::Type *type = v->getType();
        return !type->isVectorTy() ? one_double : type->getScalarSizeInBits() == 64 ? two_doubles : four_floats;
    }
    std::set<llvm::AllocaInst *> stored_since(llvm::BasicBlock *b) const;
};

}  // namespace p18
