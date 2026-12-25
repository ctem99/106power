// The JIT: makes POWER8 code of guest code while the program runs, a region at a time and in one pass. It is C++ without
// LLVM and without a C library, and allocates nothing: the caller gives it its memory. 64-bit guest code; what it has no
// code of its own for, a routine does whole (whole.h), and what instructions.tsv does not name goes to p18_untranslated.
//
// Registers in its code: rax to r15 in r14 to r29, the poll page in r30, the state block in r31; r3 to r8 and r0 for work,
// r9 to r12 for what the flags are made of (maker.h). r2 and r13 are the program's.
//
// Entry and exit. A region of the JIT is entered from outside as any other one (state.h `region`): with the whole guest state
// in the block, and it returns the address to go on at with the whole state there again. Between two of its regions the
// guest's integer registers stay in the host's; the rest of the state is in the block. Each region has three doors, the
// words of `door`:
//   outer   from C++ and the translator's code. Saves the host's registers, loads the guest's and calls the next door
//   called  a guest call: makes the host frame that `ret` gives back (maker.h `frame_`), as a call of the translator's code
//           makes one, so that both kinds call each other
//   polled  a jump backwards or to an address read at run time: reads the poll page first, which the runtime takes away to
//           stop a thread there, with rip at the region
//   inner   a jump forwards
// Every way out of the JIT's code has the address in r3 and the state as said; the lookup table, p18_find and p18_drop_stack
// are used as state.h says.
#pragma once
#include "../order.h"
#include "../state.h"
#include "encode.h"

namespace p18 {

enum class door : u8 { inner, polled, called, outer };

struct jit_options {
    order accesses = order::barrier;
    bool little = __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__;   // the host that runs the code; on the Mac either
    bool count = false;                                        // each region counts its entries: block::entries
    // To find a wrong translation by halving. The first `whole` crossings from region to region go to regions as always,
    // those after to `plain` ones: one guest instruction each, so that nothing is carried from one to the next. The number
    // is halved until one crossing makes the difference. No region is linked and none looked up in the table: jit_find sees
    // and counts every crossing. The runtime can as well take the translator's regions for the first part, since both
    // kinds are found by p18_find.
    bool halve = false;
    u64 whole = 0;
};

// What the JIT's code calls: addresses of code, not descriptors. host() fills it in the program itself; on the Mac it stays
// empty.
struct jit_host {
    u64 find, drop_stack, trap, untranslated, flags, update, string, divide, whole;
    u64 toc;                                                   // r2, for the descriptors of ELFv1
};

// The table of regions made, by guest address. A block is there from the first jump to its address on; `code` is 0 until its
// region is made, and again after it was dropped. The jumps between regions are branches to a stub at first, which looks
// the address up. When the region there is made they are turned to it, one aligned word written whole, and turned back when it
// is dropped. So a site always holds an unconditional branch, the kind of instruction that may be changed while other
// processors run it (Power ISA 2.07B Book II 1.9.1).
struct block {
    u64 address, entries;
    u32 code;                // the word of its `polled` door
    u32 length;              // guest bytes
    u32 next;                // of the blocks with one hash, by number
    u32 jumps;               // the first `site` that goes here, 0: none
    bool plain;
};

struct site {
    u32 word, stub, next;
    door to;
};

// The flags at a place of the code, and a place where a guest access may fault: maker.h, jit_fault.
struct record;
struct fault_point {
    u32 word, record;
    u64 rip;
};

struct maker;

// `area`: memory for code, writable and executable, 2^n bytes but not above 32 MB, so that every branch reaches, and aligned
// to its size. `tables`: memory for the rest, half as much as for code or more; the JIT is full when the first of them is.
struct jit_memory {
    void *area;
    u64 area_bytes;
    void *tables;
    u64 table_bytes;
};

struct jit {
    jit_options opt;
    jit_host host;
    code out;
    // The guest's code from an address on, and how many bytes of it may be read (15 are enough); 0 where nothing is.
    const u8 *(*guest)(void *, u64 address, u32 *available);
    void *guest_context;

    u32 *heads;              // by hash: number of a block
    block *blocks;
    site *sites;
    fault_point *faults;
    record *records;
    maker *make;
    u32 hashes, nblocks, most_blocks, nsites, most_sites, nfaults, most_faults, nrecords, most_records;
    struct {                                                   // places of the code all regions share
        u32 enter, leave, call_state, call_address, jump_address, elsewhere, flags, carry, drop;
        u32 find, trap, untranslated, update, string, divide, whole, instruction, seldom;
        u32 end;
    } at;
    u64 crossings;
    u32 lock;
    bool usual;              // of jit_find
    bool several;            // more than one thread runs the code. The runtime sets it before the second one starts
    u32 lacks;               // the family of the last instruction met that the JIT does not know, else `families`
};

// Makes an empty JIT. False when the memory does not do.
bool jit_start(jit *, const jit_options &, const jit_host &, const jit_memory &, const u8 *(*guest)(void *, u64, u32 *), void *context);
jit_host host();

// The region at a guest address, made now if there is none; 0 when the JIT is full: then all threads leave its code, their
// lookup tables are emptied, and jit_empty makes room. What p18_find asks. Threads may call it at the same time. `usual`: the
// thread's MXCSR is in its ordinary mode (routines/sse_fp.h). A region is right in every mode, but in another one each of its
// floating-point instructions would leave it for a routine; one made for that calls the routines on its way.
region jit_find(jit *, u64 address, bool usual = true);
void jit_empty(jit *);

// A thread may run new code only after an isync of its own (Power ISA 2.07B Book II 1.9, the second case), which jit_find ends
// with. A jump of an older region that is turned to a new one would lead other threads past that. So when there are several,
// a new region's jumps go straight to the regions there are, but those of older ones to it stay on their stubs until the
// runtime calls this: at a time when each thread is stopped or has made an isync, or a system call, since the last region
// was made.
void jit_link(jit *);

// Guest code in from..to was written or taken away: no jump goes to a region made of it any more. The caller takes them out of
// the threads' lookup tables; one that runs such a region goes on in it until it leaves.
void jit_drop(jit *, u64 from, u64 to);

// Whether an address is in the JIT's code, and after a fault there: writes the guest's state, as it is before the instruction
// that faulted, into the block, from the host's 32 registers. False when no guest access and no poll is at `pc`.
bool jit_has(const jit *, u64 pc);
bool jit_fault(const jit *, u64 pc, const u64 *registers, state *);

// A string instruction, and all that p18_jit_string is told of a repeated one.
enum class string_kind : u8 { none, movs, stos, lods, scas, cmps };
constexpr string_kind string_kind_of(u32 op) {
    switch (op) {
    case op_movsb: case op_movsw: case op_movsd_string: case op_movsq: return string_kind::movs;
    case op_stosb: case op_stosw: case op_stosd: case op_stosq: return string_kind::stos;
    case op_lodsb: case op_lodsw: case op_lodsd: case op_lodsq: return string_kind::lods;
    case op_scasb: case op_scasw: case op_scasd: case op_scasq: return string_kind::scas;
    case op_cmpsb: case op_cmpsw: case op_cmpsd_string: case op_cmpsq: return string_kind::cmps;
    }
    return string_kind::none;
}
constexpr u64 string_word(const insn &i, u32 segment) {
    return u64(string_kind_of(i.op)) | u64{i.size} << 8 | u64{i.address_size} << 16 | u64{(i.prefixes & prefix_repne) != 0} << 24 | u64{segment} << 32;
}

extern "C" {
// Routines only the JIT calls. A whole repeated string instruction, told by string_word(). And the divide of rDX:rAX by a
// number of 64 bits: gives 1 when it raises #DE and nothing was changed, else 0.
u64 p18_jit_string(state *, u64 what);
u64 p18_jit_divide(state *, u64 d, u64 is_signed);
}

}  // namespace p18
