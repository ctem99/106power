// cpuid, the thread's number for rdtscp, fxsave and fxrstor. Pages: the Intel manual's PDF.
#include "x87.h"
#include "routine.h"

namespace p18 {

extern "C" void p18_mxcsr_enter(const state *);
extern "C" u64 p18_mxcsr_leave(const state *);

namespace {

struct answer {
    u32 a, b, c, d;
};

constexpr u32 four(const char *s) { return u32(u8(s[0])) | u32(u8(s[1])) << 8 | u32(u8(s[2])) << 16 | u32(u8(s[3])) << 24; }
constexpr answer text(const char *s) { return {four(s), four(s + 4), four(s + 8), four(s + 12)}; }

u32 at_most(u64 n, u32 top) { return n < top ? u32(n) : top; }
u32 bits_for(u64 n) { return n < 2 ? 0 : 64 - u32(__builtin_clzll(n - 1)); }      // to number n things

// The processor that is presented: an i7-920 without what no program can use here, with the host's threads. A leaf it does
// not have answers as its highest basic one, 0BH (p. 442).
answer presented(u32 leaf, u32 sub) {
    host_threads h;
    p18_host_threads(&h);
    const u32 id = u32(h.number);                                     // the x2APIC ID: a core has a power of 2 of threads
    const u32 cores = at_most(h.all / h.per_core - 1, 63) << 26;
    switch (leaf) {
    case 0: return {0xB, four("Genu"), four("ntel"), four("ineI")};
    case 1: return {0x106A5, id << 24 | at_most(h.all, 255) << 16 | 0x0800, 0x00982201, 0x1F8BFBFF};       // p. 449
    case 2: return {0x55035A01, 0x00F0B2E4, 0, 0x09CA212C};
    case 4: {                                                          // the caches: L1 and L2 are a core's, p. 461
        const u32 core = cores | at_most(h.per_core - 1, 4095) << 14;
        switch (sub) {
        case 0: return {core | 0x121, 0x01C0003F, 0x3F, 0};
        case 1: return {core | 0x122, 0x00C0003F, 0x7F, 0};
        case 2: return {core | 0x143, 0x01C0003F, 0x1FF, 0};
        case 3: return {cores | at_most(h.all - 1, 4095) << 14 | 0x163, 0x03C0003F, 0x1FFF, 2};
        default: return {0, 0, 0, 0};
        }
    }
    case 3:
    case 5: case 6: case 7: case 8: case 9: case 0xA:
    case 0x80000005: return {0, 0, 0, 0};
    case 0x80000000: return {0x80000008, 0, 0, 0};
    case 0x80000001: return {0, 0, 1, 0x28100800};
    case 0x80000002: return text("Intel(R) Core(TM");
    case 0x80000003: return text(") i7 CPU       9");
    case 0x80000004: return text("20  on POWER8\0\0\0");
    case 0x80000006: return {0, 0, 0x01006040, 0};
    case 0x80000007: return {0, 0, 0, 0x100};
    case 0x80000008: return {0x3024, 0, 0, 0};
    default:                                                           // the levels of threads, p. 479
        switch (sub) {
        case 0: return {bits_for(h.per_core), u32(h.per_core), 0x100, id};
        case 1: return {bits_for(h.all), u32(h.all), 0x201, id};
        default: return {0, 0, sub & 0xFF, id};
        }
    }
}

constexpr u64 mxcsr_known = 0xFFFF;                  // MXCSR_MASK: every bit but the reserved ones, p. 293

}  // namespace

extern "C" {

// It lets nothing before it pass (p. 907).
[[gnu::noinline]] void p18_cpuid(state *s) {
    asm volatile("sync\n\tisync" : : : "memory");
    const answer r = presented(u32(s->gpr[0]), u32(s->gpr[1]));
    s->gpr[0] = r.a;
    s->gpr[3] = r.b;
    s->gpr[1] = r.c;
    s->gpr[2] = r.d;
}

// IA32_TSC_AUX
u64 p18_thread_number(state *) {
    host_threads h;
    p18_host_threads(&h);
    return u32(h.number);
}

// p. 1116-1121. wide: with REX.W, whose pointers have 64 bits and no selectors; without it those are 0, as fnstenv has them.
// The reserved bytes are 0 but for 416 to 463, which stay as they are; 464 to 511 are the program's.
[[gnu::noinline]] void p18_fxsave(state *s, u64 at, u64 wide, u64 registers) {
    const u64 top = s->x87_status >> 11 & 7;
    store<u16>(at, u16(s->x87_control));
    store<u16>(at + 2, u16(s->x87_status));
    store<u16>(at + 4, u8(s->x87_tag));
    store<u16>(at + 6, u16(s->x87_opcode));
    store<u64>(at + 8, wide ? s->x87_ip : u32(s->x87_ip));
    store<u64>(at + 16, wide ? s->x87_dp : u32(s->x87_dp));
    store<u32>(at + 24, u32(p18_mxcsr_leave(s)));
    store<u32>(at + 28, mxcsr_known);
    for (u32 k = 0; k < 8; k++) {
        const x87_value &v = s->x87[(top + k) & 7];
        store<u64>(at + 32 + 16 * k, v.significand);
        store<u64>(at + 40 + 16 * k, u16(v.sign_exponent));
    }
    for (u32 k = 0; k < registers; k++) {
        store<u64>(at + 160 + 16 * k, s->xmm[k][0]);
        store<u64>(at + 168 + 16 * k, s->xmm[k][1]);
    }
}

// p. 1113. MXCSR has no reserved bit set: the caller looked. All is read before anything is changed.
[[gnu::noinline]] void p18_fxrstor(state *s, u64 at, u64 wide, u64 registers) {
    const u64 control = load<u16>(at), status = load<u16>(at + 2), tag = load<u8>(at + 4), opcode = load<u16>(at + 6);
    const u64 ip = load<u64>(at + 8), dp = load<u64>(at + 16), mxcsr = load<u32>(at + 24);
    x87_value value[8];
    u64 lanes[16][2];
    for (u32 k = 0; k < 8; k++)
        value[k] = {load<u64>(at + 32 + 16 * k), load<u16>(at + 40 + 16 * k)};
    for (u32 k = 0; k < registers; k++) {
        lanes[k][0] = load<u64>(at + 160 + 16 * k);
        lanes[k][1] = load<u64>(at + 168 + 16 * k);
    }
    s->x87_control = (control & 0x1F3F) | 0x40;
    const u64 flags = status & 0x7F7F;               // ES and B say whether a flag is up that is not masked
    s->x87_status = flags | (flags & ~control & 0x3F ? x87_es | x87_busy : 0);
    s->x87_tag = tag;
    s->x87_opcode = opcode & 0x7FF;
    s->x87_ip = wide ? ip : u32(ip);
    s->x87_dp = wide ? dp : u32(dp);
    s->mxcsr = mxcsr;
    for (u32 k = 0; k < 8; k++)
        s->x87[((status >> 11) + k) & 7] = value[k];
    for (u32 k = 0; k < registers; k++) {
        s->xmm[k][0] = lanes[k][0];
        s->xmm[k][1] = lanes[k][1];
    }
    p18_mxcsr_enter(s);
}

}  // extern "C"

}  // namespace p18
