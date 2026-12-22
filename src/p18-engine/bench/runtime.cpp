// The part of the bench adapter that runs on the POWER8 side: carries the bench's state block (state.h of the test
// bench) into the engine's and back, and goes from region to region while control stays inside the code of a case.
#include "../routines/routine.h"
#include P18_BENCH_STATE

namespace p18 {

extern "C" u64 p18_flags(u64 kind, u64 result, u64 operand, u64 bits);

struct bench_code {
    u64 address, length;
    const region *regions;                           // for each byte of the code the region that begins there, or 0
};

extern "C" {

// scratch[0]: what ends the case, as the bench writes it
u64 p18_trap(state *s, u64 vector, u64) {
    s->scratch[0] = P18_EXCEPTION(vector);
    return s->rip;
}

u64 p18_untranslated(state *s) {
    s->scratch[0] = P18_NOT_TRANSLATED;
    return s->rip;
}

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
    while (rip - code->address < code->length && !s.scratch[0]) {
        s.rip = rip;
        region r = code->regions[rip - code->address];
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
    b->mxcsr = u32(s.mxcsr);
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
