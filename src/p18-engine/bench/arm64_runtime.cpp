// The part of the arm64 bench's adapter that runs on the POWER8 side: carries the bench's state (bench.h of the arm64 bench) into the
// engine's and back, and goes from region to region while control stays inside the code of a case.
#include "../arm64/exact.h"
#include "../arm64/state.h"
#include P18_ARM64_BENCH_H

namespace p18::arm64 {

// The adapter's: for each code the regions that begin at its words.
extern "C" const region *const a64_regions[];

static lookup_entry table[lookup_entries];
constexpr u64 stack_room = 0x8000;

extern "C" {

// scratch[0]: what ends the case; [1]: the number of the code; [2]: where to go on; [3]: a64_run's __builtin_setjmp buffer
[[noreturn, gnu::noinline]] void p18_drop_stack(p18::state *s, u64 address) {
    s->scratch[2] = address;
    __builtin_longjmp(reinterpret_cast<void **>(s->scratch[3]), 1);
}

static u64 length;                                       // of the code, in bytes

static region region_at(const p18::state *s, u64 address) {
    const u64 at = address - a64_address(u32(s->scratch[1]));
    return at < length && !(at & 3) ? a64_regions[s->scratch[1]][at / 4] : nullptr;
}

region p18_find(p18::state *s, u64 address) {
    const region r = region_at(s, address);
    if (!r)
        p18_drop_stack(s, address);
    return r;                                            // not into the table: the next case has other code there
}

static p18::state *engine(state *s) { return reinterpret_cast<p18::state *>(s); }

u64 p18_arm64_trap(state *s, u64 what, u64) {
    s->scratch[0] = trap(what) == trap::breakpoint ? a64_breakpoint : trap(what) == trap::alignment ? a64_alignment :
                    trap(what) == trap::floating ? a64_floating : a64_undefined;
    p18_drop_stack(engine(s), s->pc);
}

u64 p18_arm64_syscall(state *s, u64) { return p18_arm64_trap(s, u64(trap::undefined), 0); }      // the bench has no case with one

u64 p18_untranslated(p18::state *s) {
    s->scratch[0] = a64_not_translated;
    p18_drop_stack(s, reinterpret_cast<state *>(s)->pc);
}

void p18_arm64_code_changed(state *, u64) {}

[[gnu::noinline]] void a64_run(a64_state *b, u32 number, const a64_code *code) {
    state s;
    u64 *all = reinterpret_cast<u64 *>(&s);
    for (u32 k = 0; k < sizeof s / 8; k++)
        all[k] = 0;
    for (u32 k = 0; k < 32; k++) {
        s.x[k] = b->x[k];
        s.v[k][0] = b->v[k][0];
        s.v[k][1] = b->v[k][1];
    }
    s.flag_kind = flags_plain;
    s.flag_bits = b->nzcv;
    s.tpidr = b->tpidr;
    s.fpcr = b->fpcr;
    s.fpsr = b->fpsr;
    void *buffer[5];
    s.scratch[1] = number;
    s.scratch[3] = reinterpret_cast<u64>(buffer);
    s.lookup = reinterpret_cast<u64>(table);
    s.poll_page = s.lookup;
    s.host_stack_limit = reinterpret_cast<u64>(__builtin_frame_address(0)) - stack_room;
    table[0].address = 1;                                // no entry has an address of its own place
    static u64 pc;
    pc = b->pc;
    const u32 count = code->count;
    length = 4ull * (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ ? count : __builtin_bswap32(count));
    p18_arm64_enter_floats(&s);
    if (__builtin_setjmp(buffer))
        pc = s.scratch[2];
    while (!s.scratch[0]) {
        const region r = region_at(engine(&s), pc);
        if (!r)
            break;
        pc = r(engine(&s));
    }
    for (u32 k = 0; k < 32; k++) {
        b->x[k] = s.x[k];
        b->v[k][0] = s.v[k][0];
        b->v[k][1] = s.v[k][1];
    }
    b->nzcv = p18_arm64_flags(s.flag_kind, s.flag_result, s.flag_operand, s.flag_bits);
    b->tpidr = s.tpidr;
    b->fpcr = s.fpcr;
    b->fpsr = p18_arm64_read_fpsr(&s);
    b->pc = pc;
    b->exception = s.scratch[0];
}

}  // extern "C"

}  // namespace p18::arm64
