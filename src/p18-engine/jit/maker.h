// What makes one region of the JIT. The families of instructions are in the files of their names; maker.cpp has what they
// share: registers, memory, the way through a region and out of it; flags.cpp what is known of the flags.
#pragma once
#include "jit.h"

namespace p18 {

// Registers. A guest register has the same host register everywhere.
enum : u32 { first_guest = 14, page_register = 30, state_register = 31, first_temporary = 3, last_temporary = 8, first_slot = 9, last_slot = 12 };
constexpr u32 host_of(u32 guest) { return first_guest + guest; }
enum : u32 { rax = 14, rcx = 15, rdx = 16, rsp = 18, rbp = 19, rsi = 20, rdi = 21 };

// The host frame of a region: 112 bytes that a called routine may use, then these.
enum : s64 {
    frame_size = 160,
    frame_sp = 112,          // rsp before the guest's call
    frame_link = 120,        // of shared code that calls a routine
    frame_next = 128,        // the address after the guest's call
    frame_address = 136,     // the address call_address looks for
    frame_other = 144,       // the link of `elsewhere`
    frame_free = 152,        // of an instruction, across a routine
};

// Bits of the condition register's first field.
enum : u32 { is_lt = 0, is_gt = 1, is_eq = 2 };

// A number that is known, in a register or as a constant. `clean`: nothing but zeros above its size.
struct source {
    u8 reg;                  // 0: the constant
    bool clean;
    int number;
    static source of(u32 reg, bool clean = false) { return {u8(reg), clean, 0}; }
    static source of_number(int n) { return {0, false, n}; }
};

// What the flags are made of, where no instruction has asked for them yet. The first kinds are the state block's (state.h
// flags_*), `in_state` says that it is there; the others are turned into one of them when they go there.
enum class made : u8 {
    in_state,
    add,                     // result, operand, and the carry that came in in `bits`
    sub,                     // the same with the number subtracted and the borrow; `first` it was subtracted from, if still there
    result,                  // CF, AF, OF in `bits`
    plain,                   // all in `bits`
    inc, dec,                // result, and the CF from before in `bits`
    shl, shr, sar,           // result; `operand` was shifted by the constant in `bits`
    multiply,                // `operand` by `first`, signed when `bits` is 1: CF and OF say that the upper half counts
    carry,                   // CF in `bits`, the others in the state block
};
struct record {
    made kind;
    u8 size;
    bool has_result, has_first;
    bool stored;             // the state block has the same
    source result, operand, bits, first;
};

// An address: a + b, a being 0 or a register, or a + d for bytes.
struct place {
    u8 a, b;
    bool near;
    short d;
};

// A bit of the condition register, and what it is when the condition holds.
struct condition {
    u8 bit;
    bool when;
};

// What an instruction does to the six flags: which it needs, which it surely replaces; and whether the state must be whole
// before it, since it may fault or leave.
struct flag_use {
    u32 reads, writes;
    bool whole, known;       // known: the JIT makes code for it
};
flag_use use_of(const insn &);
bool left_to_routine(u32 op);                            // of the families of vectors.cpp
bool of_pairs(u32 op);                                   // of sse3, in floats.cpp
bool ends_region(u32 op);                                // misc.cpp
constexpr u32 cf = 1u << at_cf, pf = 1u << at_pf, af = 1u << at_af, zf = 1u << at_zf, sf = 1u << at_sf, of = 1u << at_of;
u32 read_by_condition(u32 condition);

constexpr u32 open_all = 7;                             // maker::open: every kind of access may be before
constexpr u32 most_instructions = 64, most_stubs = 4 * most_instructions;
static_assert(most_region_bytes == 15 * most_instructions);

// From a region's function pointer to its `polled` door, in words: the descriptor, where a pointer is that of one (ELFv1), and
// the doors `outer` and `called`, of 3 instructions each.
constexpr u32 words_before(const code &c) { return c.little ? 6 : 12; }
inline region region_of(const jit &j, u32 polled) { return reinterpret_cast<region>(j.out.base + polled - words_before(j.out)); }

// Code that is seldom run and stands behind the region's: reached by the bc at `from`.
struct stub {
    enum kind : u8 {
        go,                  // to `target`
        trap,                // the exception `target`
        drop,                // no room on the host's stack for a call; its address is in r3
        elsewhere,           // a call came back with another address than the one after it
        exchange,            // an address that is no multiple of its size: `to` = the number at `at`, `value` put there
        divide,              // rDX:rAX by `value`, signed when `size` is 1
        seldom,              // the instruction by the routine that does it whole: whole.h; `target` is where its words are
        product, root,       // the same, if not only a zero made the test fail: floats.cpp
        loaded_zero, stored_zero, small,     // the same, if the number is not what these say: x87.cpp
        changed,             // the region's bytes are other ones than it was made of
    } what;
    u8 size, to, at, value;  // of product and root registers of VSX, and in `size` 1 for doubles, 2 for scalars
    u32 from, back;          // the bc, and where to go on
    u64 target, pc;
    record flags;
};

struct maker {
    jit &j;
    code &c;

    // the region
    u64 address;
    u32 count;               // instructions
    insn list[most_instructions];
    u64 pcs[most_instructions + 1];
    u8 bytes[most_region_bytes];         // what they were decoded from
    u32 span;                // how many: beyond the last instruction what it was not told from, when it is none
    u32 live[most_instructions + 1];     // flags that someone needs before the instruction
    u32 door_word;           // of the `polled` door
    bool ended;              // the last instruction has left the region
    bool wrong;              // no temporary left or a branch out of reach: made again with fewer instructions

    // the instruction
    const insn *i;
    u64 pc, next;
    bool live_after;         // someone needs flags after it
    u32 live_flags;          // which
    u32 temporaries, taken;
    bool condition_held;     // the condition register holds one that is still to be used
    u64 words_at;            // its words for the routine that does it whole, once they are written
    u32 held, again;         // of a loop on a reservation: the register with the address, and where it starts

    // what is known at this place of the region
    record flags;
    u32 open;                // of barriers, as in lift/memory.cpp: earlier accesses that no barrier follows yet
    u32 short_registers;     // guest registers whose upper 32 bits are 0, by host number
    u32 zero_registers;      // guest registers that are 0
    u32 extended;            // rDX is the sign of rAX, both of this size; 0: not known
    u32 copies;              // XMM registers that a vector register holds too (vectors.cpp)
    u32 vectors_taken;       // vector registers this instruction uses
    bool turner_known;       // one holds what turns the bytes round
    bool calm;               // no x87 exception waits
    bool in_mmx;             // that, and TOP is 0 and no register is empty
    bool usual;              // MXCSR is in its ordinary mode: floats.cpp
    bool one_known[2];       // VSX's register 0 holds 1.0 in both doubles, 1 in all four singles
    u8 fine[16];             // lanes of the XMM registers that are zero or a normal number not near the smallest, as doubles
                             // (the bits 0 and 1) and as singles (2 to 5)

    stub stubs[most_stubs];
    u32 nstubs;
    struct {
        u64 target;
        u32 word, stub;
        door to;
    } jumps[most_stubs];     // that become a `site` each
    u32 njumps;

    maker(jit &j) : j(j), c(j.out) {}
    void run(block &);                                   // makes it; not when the code is full after

    // maker.cpp: registers
    u32 temporary();
    u32 slot();                                          // one of r9 to r12, for a number the flags will need
    u32 slot_or_temporary() { return live_after ? slot() : temporary(); }
    void writing(u32 reg);                               // before a guest register is written: keeps what the flags need of it
    void used_as(u32 bits, u32 reg);                     // sets what is known after a write of 32 or 64 bits
    u32 zeros(u32 reg, u32 bits, bool clean, u32 to = 0);          // with zeros, or its sign, above its lowest bits
    u32 signs(u32 reg, u32 bits, u32 to = 0);
    bool clean(u32 reg, u32 bits) const { return bits == 64 || (bits == 32 && short_registers >> reg & 1); }
    void add_constant(u32 to, u32 from, s64 number);
    void move_bit(u32 to, u32 from, u32 at, u32 place);            // to = the bit alone, at its new place
    void insert_bit(u32 to, u32 from, u32 at, u32 place);

    // operands: a register or a number, read from memory if it must be. `clean` tells the same as in `source`
    source read(const operand &, u32 to = 0);
    u32 read_register(const operand &, bool *clean = nullptr);     // never a number
    void write(const operand &, u32 reg, bool clean = false);
    void write_guest(u32 guest, u32 bits, u32 reg, bool clean = false);
    static u32 whole_target(const operand &o) { return o.kind == gpr && o.size >= 32 ? host_of(o.reg) : 0; }

    // memory
    place address_of(const operand &, s64 more = 0);
    u32 sum(const operand &, u32 to, s64 more = 0);      // the address without segment in one register, 64 bits
    u32 single(place);                                   // in one register
    place at_register(u32 reg, s64 more);
    static bool based(const operand &o) { return o.segment == seg_fs || o.segment == seg_gs; }
    static s64 base_of(const operand &o) { return o.segment == seg_fs ? __builtin_offsetof(state, fs_base) : __builtin_offsetof(state, gs_base); }
    void order_access(bool store);
    void fault();                                        // the next word may fault on a guest address
    void guest_load(u32 bits, u32 to, place);            // zeros above
    void guest_store(u32 bits, u32 from, place);
    void turn(u32 bits, u32 to, u32 from);               // between a number and how it lies in memory; `to` is another one
    void swap(u32 bits, u32 to, u32 from);               // the bytes the other way round

    // vectors.cpp
    u32 vector();                                        // one for the instruction to use
    u32 xmm(u32 n);                                      // the one that holds an XMM register
    void set_xmm(u32 n, u32 v);
    void forget_vectors();                               // a routine was called, which may have used them
    void forget();                                       // one that has the guest's state to change
    u32 byte_turner();
    u32 aligned(const operand &);                        // the address in one register, tested
    void guest_load_vector(u32 v, u32 at);
    void guest_store_vector(u32 v, u32 at);
    void load_literal(u32 v, u64 left, u64 right);

    // floats.cpp
    void ordinary_mode();                                // looks at MXCSR, if the region has not yet
    u32 zeros_allowed(const stub &);

    // x87.cpp
    u32 x87_goes_on(const stub &);

    // flags.cpp
    void spill();                                        // to the state block, and frees r9 to r12
    void store(const record &);                          // to the state block, `flags` stays as it is
    void replace() { flags.kind = made::in_state; }      // the instruction writes all flags and can no longer fault
    void set_result(u32 size, source result, source bits);
    u32 result();                                        // of the record, in a register
    source carry();                                      // CF as 0 or 1. May call a routine: before any temporary is taken
    bool others_live() const { return live_flags & ~cf; }
    void set_carry(source bit);                          // CF alone; the others are in the state block if someone needs them
    u32 word();                                          // the six flags in a register of the record. The same
    void set_word(u32 reg);
    condition holds(u32 which);                          // an x86 condition. The same
    void compare(source a, source b, bool is_signed, u32 size);
    condition word_holds(u32 reg, u32 which);
    void compare_overflow(const record &);              // equal when nothing went over
    void shift_bits(const record &, u32 to);
    void step_bits(const record &, u32 to);

    // the way out
    void set_rip(u64);
    void jump(u64 target, door);                         // a branch that is linked
    void leave_region(u64 target);                       // stores the flags and jumps
    void fallthrough() { leave_region(next); }
    void branch(condition taken, u64 target);
    stub &otherwise(enum stub::kind, u32 bit, bool when, u64 target = 0);  // to a stub when the bit is so
    void trap_if(u32 bit, bool when, u32 vector) { otherwise(stub::trap, bit, when, vector); }

    // the families; false: not done
    bool moves();
    bool arithmetic();
    bool shifts();
    bool muldiv();
    bool strings();
    bool control();
    bool vector_instruction();
    bool misc();
    bool atomics();
    void hold(place, u32 bits, u32 kept = 0);            // atomics.cpp: the address of a loop on a reservation
    void reserve(u32 bits, u32 to);                      // its start and end
    void commit(u32 bits, u32 from);
    place update_at(const operand &);                    // the same for what may have a lock prefix, spill() included
    void update_load(u32 bits, u32 to, place);
    void update_store(u32 bits, u32 from, place);
    bool floating_point();
    bool x87();
    bool by_routine();                                   // whole.h
    u64 whole_words_of_it();                             // where the words are that tell the routine of it
    stub &seldom(enum stub::kind, u32 bit, bool when);   // to the routine when the bit is so, and on in another region
    void raise(u32 vector, u32 error = 0, bool after = false);
    void exchange();
    void push(u32 bits, u32 reg);
    void leave_frame();                                  // the instructions of `leave`: r3 is where to go on

   private:
    void read_code(u32 most, watched);
    void compare_bytes(u32 kept);
    void find_live();
    bool translate(block &);
    void untranslated();
    void write_stubs();
    void count_entry(u64 *counter);
};

}  // namespace p18
