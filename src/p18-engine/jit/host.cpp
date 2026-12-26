// What the JIT has in the program alone, not where it is built into the bench on another machine: the routines that only it
// calls (jit.h), the addresses of the runtime's, and the guest's state after a fault.
#include "../routines/routine.h"
#include "maker.h"
#include "whole.h"

namespace p18 {

extern "C" {
u64 p18_divide(u64 upper, u64 lower, u64 d);
u64 p18_flags(u64 kind, u64 result, u64 operand, u64 bits);
u64 p18_update(state *, u64 at, u64 bytes, u64 how, u64 value, u64 expected);
u64 p18_trap(state *, u64 vector, u64 error);
u64 p18_untranslated(state *);
}

namespace {

constexpr u64 page = 4096;

// Its registers are those of the state block, and exact after each element or block: a fault finds how far it came.
struct string {
    state *s;
    u64 mask, from_base;     // of the registers' size; the segment of what RSI points to
    s64 step;
    u64 cut(u64 v) const { return v & mask; }
    u64 from() const { return from_base + cut(s->gpr[6]); }
    u64 to() const { return cut(s->gpr[7]); }
    u64 left() const { return cut(s->gpr[1]); }
    void count(u64 n) { s->gpr[1] = cut(s->gpr[1] - n); }
    void move_from(u64 n) { s->gpr[6] = cut(s->gpr[6] + u64(step) * n); }
    void move_to(u64 n) { s->gpr[7] = cut(s->gpr[7] + u64(step) * n); }
};

// 64 bytes inside one page of each operand; x86 orders neither the loads nor the stores of a repeated instruction among
// themselves, and all loads are before all stores.
inline void copy_64(u64 from, u64 to) {
    before_load();
    xmm a, b, c, d;
    asm volatile("1:\tlxvd2x %x0,0,%4\n2:\tlxvd2x %x1,%5,%4\n3:\tlxvd2x %x2,%6,%4\n4:\tlxvd2x %x3,%7,%4"
                 P18_MAPPED("1b") P18_MAPPED("2b") P18_MAPPED("3b") P18_MAPPED("4b")
                 : "=&wa"(a), "=&wa"(b), "=&wa"(c), "=&wa"(d) : "r"(from), "b"(16), "b"(32), "b"(48) : "memory");
    before_store();
    asm volatile("1:\tstxvd2x %x0,0,%4\n2:\tstxvd2x %x1,%5,%4\n3:\tstxvd2x %x2,%6,%4\n4:\tstxvd2x %x3,%7,%4"
                 P18_MAPPED("1b") P18_MAPPED("2b") P18_MAPPED("3b") P18_MAPPED("4b")
                 : : "wa"(a), "wa"(b), "wa"(c), "wa"(d), "r"(to), "b"(16), "b"(32), "b"(48) : "memory");
}

inline void copy_16(u64 from, u64 to) {
    before_load();
    xmm a;
    asm volatile("1:\tlxvd2x %x0,0,%1" P18_MAPPED("1b") : "=wa"(a) : "r"(from) : "memory");
    before_store();
    asm volatile("1:\tstxvd2x %x0,0,%1" P18_MAPPED("1b") : : "wa"(a), "r"(to) : "memory");
}

inline void fill(u64 to, xmm v, bool all_64) {
    before_store();
    if (all_64)
        asm volatile("1:\tstxvd2x %x0,0,%1\n2:\tstxvd2x %x0,%2,%1\n3:\tstxvd2x %x0,%3,%1\n4:\tstxvd2x %x0,%4,%1"
                     P18_MAPPED("1b") P18_MAPPED("2b") P18_MAPPED("3b") P18_MAPPED("4b")
                     : : "wa"(v), "r"(to), "b"(16), "b"(32), "b"(48) : "memory");
    else
        asm volatile("1:\tstxvd2x %x0,0,%1" P18_MAPPED("1b") : : "wa"(v), "r"(to) : "memory");
}

template <class T> void moves(string x) {
    // a block's stores must not change what a later load of it reads
    const bool blocks = x.step > 0 && !x.from_base;
    for (u64 n; (n = x.left());) {
        const u64 from = x.from(), to = x.to(), room = page - ((from & (page - 1)) > (to & (page - 1)) ? from & (page - 1) : to & (page - 1));
        if (blocks && n >= 16 / sizeof(T) && room >= 16 && to - from >= 64) {
            const bool much = n >= 64 / sizeof(T) && room >= 64;
            much ? copy_64(from, to) : copy_16(from, to);
            const u64 done = (much ? 64 : 16) / sizeof(T);
            x.count(done);
            x.move_from(done);
            x.move_to(done);
            continue;
        }
        store<T>(to, load<T>(from));
        x.count(1);
        x.move_from(1);
        x.move_to(1);
    }
}

template <class T> void stores(string x) {
    const T v = T(x.s->gpr[0]);
    u64 whole = turned(v);                               // as it lies in memory, over and over
    for (u32 k = sizeof(T); k < 8; k *= 2)
        whole |= whole << 8 * k;
    const xmm all = {whole, whole};
    for (u64 n; (n = x.left());) {
        const u64 to = x.to(), room = page - (to & (page - 1));
        if (x.step > 0 && n >= 16 / sizeof(T) && room >= 16) {
            const bool much = n >= 64 / sizeof(T) && room >= 64;
            fill(to, all, much);
            const u64 done = (much ? 64 : 16) / sizeof(T);
            x.count(done);
            x.move_to(done);
            continue;
        }
        store<T>(to, v);
        x.count(1);
        x.move_to(1);
    }
}

template <class T> void loads(string x) {
    while (x.left()) {
        const T v = load<T>(x.from());
        u64 &a = x.s->gpr[0];
        a = sizeof(T) >= 4 ? u64(v) : (a & ~u64(T(~T(0)))) | u64(v);
        x.count(1);
        x.move_from(1);
    }
}

// scas and cmps: until the count ends, or two numbers that are equal (repne) or not (repe). The flags of the last pair are
// written at the end: a fault leaves those from before the instruction.
template <class T> void compares(string x, bool with_from, bool until_equal) {
    u64 a = x.s->gpr[0], b = 0;
    if (!x.left())
        return;
    do {
        if (with_from)
            a = load<T>(x.from());
        b = load<T>(x.to());
        x.count(1);
        if (with_from)
            x.move_from(1);
        x.move_to(1);
    } while (x.left() && (T(a) == T(b)) != until_equal);
    x.s->flag_kind = flags_sub | u64(sizeof(T) * 8) << 8;
    x.s->flag_result = a - b;
    x.s->flag_operand = b;
    x.s->flag_bits = 0;
}

template <class T> void any(string x, string_kind kind, bool repne) {
    switch (kind) {
    case string_kind::movs:
        moves<T>(x);
        break;
    case string_kind::stos:
        stores<T>(x);
        break;
    case string_kind::lods:
        loads<T>(x);
        break;
    default:
        compares<T>(x, kind == string_kind::cmps, repne);
    }
}

}  // namespace

extern "C" u64 p18_jit_string(state *s, u64 what) {
    const string_kind kind = string_kind(what & 0xFF);
    const u32 size = what >> 8 & 0xFF, segment = what >> 32 & 0xFF;
    const bool repne = what >> 24 & 1;
    string x;
    x.s = s;
    x.mask = (what >> 16 & 0xFF) == 64 ? ~u64{0} : 0xFFFFFFFF;
    x.from_base = segment == seg_fs ? s->fs_base : segment == seg_gs ? s->gs_base : 0;
    x.step = s->other_flags >> 10 & 1 ? -s64(size / 8) : s64(size / 8);
    if (size == 8)
        any<u8>(x, kind, repne);
    else if (size == 16)
        any<u16>(x, kind, repne);
    else if (size == 32)
        any<u32>(x, kind, repne);
    else
        any<u64>(x, kind, repne);
    return 0;
}

// The magnitudes are divided and the signs put on after, as the translator does it (lift/muldiv.cpp).
extern "C" u64 p18_jit_divide(state *s, u64 d, u64 is_signed) {
    u64 lower = s->gpr[0], upper = s->gpr[2];
    const u64 minus = is_signed ? u64(s64(upper) >> 63) : 0, by_minus = is_signed ? u64(s64(d) >> 63) : 0, by = (d ^ by_minus) - by_minus;
    if (minus) {
        lower = -lower;
        upper = ~upper + (lower == 0);
    }
    if (upper >= by)
        return 1;
    const u64 q = p18_divide(upper, lower, by), r = lower - q * by, turned_ = minus ^ by_minus;
    if (is_signed && q > (~u64{0} >> 1) - turned_)       // one more for a negative quotient
        return 1;
    s->gpr[0] = (q ^ turned_) - turned_;
    s->gpr[2] = (r ^ minus) - minus;
    return 0;
}

// ---- the runtime's addresses

template <class F> static u64 code_of(F *f, u64 &toc) {
#if _CALL_ELF == 1
    const u64 *descriptor = reinterpret_cast<const u64 *>(f);
    if (toc && toc != descriptor[1])                     // one r2 serves all that the JIT calls
        __builtin_trap();
    toc = descriptor[1];
    return descriptor[0];
#else
    (void)toc;
    return reinterpret_cast<u64>(f);
#endif
}

jit_host host() {
    jit_host h{};
    h.find = code_of(p18_find, h.toc);
    h.drop_stack = code_of(p18_drop_stack, h.toc);
    h.trap = code_of(p18_trap, h.toc);
    h.untranslated = code_of(p18_untranslated, h.toc);
    h.flags = code_of(p18_flags, h.toc);
    h.update = code_of(p18_update, h.toc);
    h.string = code_of(p18_jit_string, h.toc);
    h.divide = code_of(p18_jit_divide, h.toc);
    h.whole = code_of(p18_jit_instruction, h.toc);
    h.changed = code_of(p18_jit_changed, h.toc);
    return h;
}

// ---- after a fault

// CF and OF of a shift of `v` by n, and OF only for 1 (maker::shift_bits).
static u64 shift_flags(made kind, u64 v, u32 n, u32 size) {
    if (kind == made::sar)
        return v >> ((n <= size ? n : size) - 1) & 1;
    const u64 top = v >> (size - 1) & 1, out = n > size ? 0 : v >> (kind == made::shl ? size - n : n - 1) & 1;
    return out | (n != 1 ? 0 : kind == made::shr ? top : top ^ (v >> (size - 2) & 1)) << at_of;
}

static const fault_point *fault_at(const jit *j, u64 pc) {
    if (!jit_has(j, pc))
        return nullptr;
    const u32 word = u32((pc - reinterpret_cast<u64>(j->out.base)) / 4);
    const u32 all = __atomic_load_n(&j->known_faults, __ATOMIC_ACQUIRE);
    u32 low = 0, high = all;
    while (low < high) {
        const u32 middle = (low + high) / 2;
        if (j->faults[middle].word < word)
            low = middle + 1;
        else
            high = middle;
    }
    return low == all || j->faults[low].word != word ? nullptr : &j->faults[low];
}

u64 jit_rip(const jit *j, u64 pc) {
    const fault_point *f = fault_at(j, pc);
    return f ? f->rip : 0;
}

bool jit_fault(const jit *j, u64 pc, const u64 *registers, state *s) {
    const fault_point *f = fault_at(j, pc);
    if (!f)
        return false;
    for (u32 k = 0; k < 16; k++)
        s->gpr[k] = registers[host_of(k)];
    if (f->rip)
        s->rip = f->rip;
    const record &r = j->records[f->record];
    if (r.kind == made::in_state || r.stored)
        return true;
    auto number = [&](source x) { return x.reg ? registers[x.reg] : u64(s64{x.number}); };
    const u64 operand = number(r.operand), bits = number(r.bits), now = r.has_result ? number(r.result) : number(r.first) - operand;
    const u32 size = r.size;
    auto set = [&](u64 kind, u64 bits_) {
        s->flag_kind = kind == flags_plain ? kind : kind | u64{size} << 8;
        s->flag_result = now;
        s->flag_operand = operand;
        s->flag_bits = bits_;
    };
    switch (r.kind) {
    case made::add:
        set(flags_add, bits);
        break;
    case made::sub:
        set(flags_sub, bits);
        break;
    case made::result:
        set(flags_result, bits);
        break;
    case made::plain:
        set(flags_plain, bits);
        break;
    case made::inc:
    case made::dec: {
        const bool up = r.kind == made::inc;
        const u64 before = up ? now - 1 : now + 1;
        set(flags_result, (bits & 1) | ((before ^ now) & u64{1} << at_af) | ((up ? now & ~before : before & ~now) >> (size - 1) & 1) << at_of);
        break;
    }
    case made::shl:
    case made::shr:
    case made::sar:
        set(flags_result, shift_flags(r.kind, operand, u32(bits), size));
        break;
    case made::multiply: {
        const u64 first = number(r.first);
        const u32 up = 64 - size;
        bool over;
        if (bits) {
            const __int128 p = __int128{s64(operand << up) >> up} * (s64(first << up) >> up);
            over = p != s64(u64(p) << up) >> up;
        } else {
            over = __extension__(unsigned __int128){operand << up >> up} * (first << up >> up) >> size;
        }
        set(flags_plain, over ? cf | of : 0);
        break;
    }
    case made::carry:
        set(flags_plain, (p18_flags(s->flag_kind, s->flag_result, s->flag_operand, s->flag_bits) & ~u64{cf}) | (bits & 1));
        break;
    default:
        break;
    }
    return true;
}

}  // namespace p18
