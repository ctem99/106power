// The part of the bench adapter that runs on the POWER8 side: carries the bench's state block (state.h of the test
// bench) into the engine's and back, and goes from region to region while control stays inside the code of a case.
#include "../routines/routine.h"
#include P18_BENCH_STATE
#ifdef P18_BENCH_JIT
#include "../jit/jit.h"
#endif

namespace p18 {

extern "C" u64 p18_flags(u64 kind, u64 result, u64 operand, u64 bits);
extern "C" void p18_mxcsr_enter(const state *);
extern "C" u64 p18_mxcsr_leave(const state *);

struct bench_code {
    u64 address, length;
#ifdef P18_BENCH_JIT
    const u8 *bytes;
#else
    const region *regions;                           // for each byte of the code the region that begins there, or 0
#endif
};

#ifdef P18_BENCH_JIT
constexpr u64 area_bytes = 1 << 20;
alignas(area_bytes) static u8 area[area_bytes];
static u64 tables[1 << 17];
constinit static jit engine{};
static const bench_code *made;                       // whose regions the JIT has

static const u8 *read(void *, u64 at, u32 *available) {
    if (at - made->address >= made->length)
        return nullptr;
    *available = u32(made->address + made->length - at);
    return made->bytes + (at - made->address);
}

static void start(const bench_code *code) {
    if (!made) {
        register u64 number asm("r0") = 125, at asm("r3") = reinterpret_cast<u64>(area), bytes asm("r4") = area_bytes, rights asm("r5") = 7;
        asm volatile("sc" : "+r"(number), "+r"(at), "+r"(bytes), "+r"(rights) : : "r6", "r7", "r8", "r9", "r10", "r11", "r12", "cr0", "ctr", "memory");
        jit_options o;                               // mprotect, for all rights
        o.accesses = p18_order;
        if (at || !jit_start(&engine, o, host(), {area, area_bytes, tables, sizeof tables}, {read}))
            __builtin_trap();
    }
    if (made != code)
        jit_empty(&engine);
    made = code;
}

static region region_at(const bench_code *, u64 address) { return jit_find(&engine, address); }
#else
static void start(const bench_code *) {}
static region region_at(const bench_code *code, u64 address) { return code->regions[address - code->address]; }
#endif

static lookup_entry table[lookup_entries];
constexpr u64 stack_room = 0x8000;                   // half of what run8 gives a routine

extern "C" {

// scratch[0]: what ends the case, as the bench writes it; [1]: the bench_code; [2]: where to go on; [3]: p18_bench_run's
// __builtin_setjmp buffer
[[noreturn, gnu::noinline]] void p18_drop_stack(state *s, u64 address) {
    s->scratch[2] = address;
    __builtin_longjmp(reinterpret_cast<void **>(s->scratch[3]), 1);
}

region p18_find(state *s, u64 address) {
    const bench_code *code = reinterpret_cast<const bench_code *>(s->scratch[1]);
    const region r = address - code->address < code->length ? region_at(code, address) : nullptr;
    if (!r)
        p18_drop_stack(s, address);
    lookup_entry &e = table[address % lookup_entries];
    e = {address, r};
    return e.code;
}

u64 p18_trap(state *s, u64 vector, u64) {
    s->scratch[0] = P18_EXCEPTION(vector);
    p18_drop_stack(s, s->rip);
}

u64 p18_untranslated(state *s) {
    s->scratch[0] = P18_NOT_TRANSLATED;
    p18_drop_stack(s, s->rip);
}

// A system that knows no call: Linux's answer to one, -ENOSYS.
u64 p18_syscall(state *s) {
    s->gpr[0] = u64(-38);
    return s->gpr[1];
}

// Linux's flat segments for programs, and none but for SS.
void p18_load_segment(state *s, u64 which, u64 selector) {
    if (which == seg_ss ? selector != 0x2B : selector > 3 && selector != 0x23 && selector != 0x2B && selector != 0x33)
        p18_trap(s, 13, selector & 0xFFFC);
    s->selector[which] = u16(selector);
    if (which == seg_fs || which == seg_gs)
        (which == seg_fs ? s->fs_base : s->gs_base) = 0;
}

// No code of a case changes.
u64 p18_jit_changed(state *, u64 address) { return address; }

// Numbers of no processor the vectors are of. What judges cpuid's and rdtscp's answers has the same.
void p18_host_threads(host_threads *h) { *h = {13, 160, 8}; }

[[gnu::noinline]] void p18_bench_run(p18_state *b, const bench_code *code) {
    state s;
    u64 *all = reinterpret_cast<u64 *>(&s);
    for (u32 k = 0; k < sizeof s / 8; k++)
        all[k] = 0;
    for (u32 k = 0; k < 16; k++) {
        s.gpr[k] = b->gpr[k];
        s.xmm[k][0] = turned(reinterpret_cast<const u64 *>(b->xmm[k])[0]);
        s.xmm[k][1] = turned(reinterpret_cast<const u64 *>(b->xmm[k])[1]);
    }
    s.flag_kind = flags_plain;
    s.flag_bits = b->rflags & six_flags;
    s.other_flags = b->rflags & ~six_flags;
    s.fs_base = b->fs_base;
    s.gs_base = b->gs_base;
    s.selector[seg_cs] = 0x33;                       // as Linux gives them to a program of 64 bits
    s.selector[seg_ss] = 0x2B;
    s.mxcsr = b->mxcsr;
    s.x87_control = b->x87cw;
    s.x87_status = b->x87sw;
    s.x87_tag = b->x87tw;
    for (u32 k = 0, top = b->x87sw >> 11 & 7; k < 8; k++) {
        const u8 *from = b->st[k];
        x87_value &to = s.x87[(top + k) & 7];
        to.significand = turned(*reinterpret_cast<const u64 *>(from));
        to.sign_exponent = from[8] | u64{from[9]} << 8;
    }

    u64 rip = b->rip;
    if (rip != code->address) {
        b->exception = P18_NOT_TRANSLATED;
        return;
    }
    void *buffer[5];
    s.scratch[1] = reinterpret_cast<u64>(code);
    s.scratch[3] = reinterpret_cast<u64>(buffer);
    s.lookup = reinterpret_cast<u64>(table);
    s.poll_page = s.lookup;
    s.host_stack_limit = reinterpret_cast<u64>(__builtin_frame_address(0)) - stack_room;
    s.alone = 1;
    static const bench_code *before;                 // the case before had other code there, maybe a longer one
    const bench_code *const both[] = {before ? before : code, code};
    for (const bench_code *c : both)
        for (u64 k = 0; k < c->length; k++)
            table[(c->address + k) % lookup_entries].address = c->address + k + 1;
    table[0].address = 1;
    before = code;
    start(code);
    p18_mxcsr_enter(&s);
    if (__builtin_setjmp(buffer))
        rip = s.scratch[2];
    while (rip - code->address < code->length && !s.scratch[0]) {
        s.rip = rip;
        region r = region_at(code, rip);
        rip = r ? r(&s) : p18_untranslated(&s);
    }

    for (u32 k = 0; k < 16; k++) {
        b->gpr[k] = s.gpr[k];
        reinterpret_cast<u64 *>(b->xmm[k])[0] = turned(s.xmm[k][0]);
        reinterpret_cast<u64 *>(b->xmm[k])[1] = turned(s.xmm[k][1]);
    }
    b->rflags = s.other_flags | p18_flags(s.flag_kind, s.flag_result, s.flag_operand, s.flag_bits);
    b->fs_base = s.fs_base;
    b->gs_base = s.gs_base;
    b->mxcsr = u32(p18_mxcsr_leave(&s));
    b->x87cw = u16(s.x87_control);
    b->x87sw = u16(s.x87_status);
    b->x87tw = u16(s.x87_tag);
    for (u32 k = 0, top = s.x87_status >> 11 & 7; k < 8; k++) {
        const x87_value &from = s.x87[(top + k) & 7];
        u8 *to = b->st[k];
        *reinterpret_cast<u64 *>(to) = turned(from.significand);
        to[8] = u8(from.sign_exponent);
        to[9] = u8(from.sign_exponent >> 8);
    }
    b->rip = rip;
    b->exception = u32(s.scratch[0]);
}

}  // extern "C"

}  // namespace p18
