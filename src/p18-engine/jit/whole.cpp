// Whole instructions (whole.h) but the x87's: SSE's and MMX's with floating-point numbers, what has a loop or a table, the
// locked ones and those that ask the runtime. Page numbers are those of the PDF of Intel's combined manual, 325462.
//
// The guest's memory is read before anything of the state changes, and written before the registers and flags are.
#include "whole.h"

#include "../routines/routine.h"
#include "../routines/sse_cvt.h"
#include "../routines/x87.h"

namespace p18 {

extern "C" {
u64 p18_flags(u64 kind, u64 result, u64 operand, u64 bits);
u64 p18_update(state *, u64 at, u64 bytes, u64 how, u64 value, u64 expected);
xmm p18_sse_exact(state *, u64 what, xmm a, xmm b);
u64 p18_sse_ordered(state *, u64 what, xmm a, xmm b);
xmm p18_sse_convert(state *, u64 what, xmm v);
u64 p18_sse_length(u64 wide, xmm v);
u64 p18_sse_strings(u64 how, xmm a, xmm b, u64 in_a, u64 in_b);
xmm p18_sse_round(state *, u64 how, xmm v);
xmm p18_sse_dot(state *, u64 what, xmm a, xmm b);
void p18_mxcsr_enter(const state *);
u64 p18_mxcsr_leave(const state *);
void p18_cpuid(state *);
u64 p18_thread_number(state *);
void p18_fxsave(state *, u64 at, u64 wide, u64 registers);
void p18_fxrstor(state *, u64 at, u64 wide, u64 registers);
}

namespace {

using namespace whole;

struct lanes {
    u64 half[2];
    u64 lane(u32 n, u32 bits) const { return cut(half[n * bits / 64] >> n * bits % 64, bits); }
    void set(u32 n, u32 bits, u64 v) {
        const u64 mask = cut(~u64{0}, bits) << n * bits % 64;
        half[n * bits / 64] = (half[n * bits / 64] & ~mask) | (v << n * bits % 64 & mask);
    }
    lanes(u64 low, u64 high) : half{low, high} {}
    lanes(xmm v) : half{v[0], v[1]} {}
    operator xmm() const { return xmm{half[0], half[1]}; }
};

// For the routines that go by a lane's place: the low half on the left, as the translator has a register (state.h). The others
// take the lanes in any order and a scalar as the first of the vector.
xmm in_place(const lanes &v) { return little_host ? xmm{v.half[1], v.half[0]} : xmm{v.half[0], v.half[1]}; }

struct unit {
    state &s;
    const whole_instruction &w;
    const insn &i;
    const operand &to, &from;                            // the first and the last

    u64 at(const operand &o) const { return address(s, w, o); }

    // ---- general registers and flags

    u64 value(const operand &o) const {
        if (o.kind == immediate)
            return cut(u64(o.value), i.size);
        return cut(s.gpr[o.reg] >> (o.high ? 8 : 0), o.size);
    }
    void write(const operand &o, u64 v) const {
        u64 &r = s.gpr[o.reg];
        if (o.size >= 32) {
            r = cut(v, o.size);
        } else {
            const u32 by = o.high ? 8 : 0;
            const u64 mask = cut(~u64{0}, o.size) << by;
            r = (r & ~mask) | (v << by & mask);
        }
    }
    u64 number(u64 from_, u32 bits) const {
        return bits == 8 ? load<u8>(from_) : bits == 16 ? load<u16>(from_) : bits == 32 ? load<u32>(from_) : load<u64>(from_);
    }
    void number(u64 to_, u32 bits, u64 v) const {
        bits == 8 ? store<u8>(to_, u8(v)) : bits == 16 ? store<u16>(to_, u16(v)) : bits == 32 ? store<u32>(to_, u32(v)) : store<u64>(to_, v);
    }
    u64 flags() const { return p18_flags(s.flag_kind, s.flag_result, s.flag_operand, s.flag_bits); }
    void flags(flag_kind kind, u64 result, u64 operand_, u64 bits) const {
        s.flag_kind = kind | u64{to.size} << 8;
        s.flag_result = result;
        s.flag_operand = operand_;
        s.flag_bits = bits;
    }
    void carry(u64 bit) const { set_flags(s, (flags() & ~u64{1u << at_cf}) | bit << at_cf); }

    // ---- vectors

    // 128 bits in memory lie at a multiple of 16, p. 4146
    bool misplaced(const operand &o) const { return o.kind == memory && o.size == 128 && at(o) & 15; }
    lanes read(const operand &o) const {                 // zeros above what is narrower
        switch (o.kind) {
        case xmm_register: return {s.xmm[o.reg][0], s.xmm[o.reg][1]};
        case mmx_register: return {s.x87[o.reg].significand, 0};
        case memory: {
            const u64 from_ = at(o);
            if (o.size == 128) {
                const u64 low = load<u64>(from_);
                return {low, load<u64>(from_ + 8)};
            }
            return {number(from_, o.size), 0};
        }
        default: return {value(o), 0};
        }
    }
    void write(const operand &o, const lanes &v) const {
        s.xmm[o.reg][0] = v.half[0];
        s.xmm[o.reg][1] = v.half[1];
    }
    // The end of what may have met an exception: #XM, if one of those not masked, and nothing is written; its flag stays.
    bool raised() const {
        const bool is = s.mxcsr & mxcsr_raise;
        s.mxcsr &= mxcsr_raise - 1;
        return is;
    }
    u64 end(const lanes &v, bool scalar = false, u32 bits = 64) const {
        if (raised())
            return simd_floating_point;
        if (scalar) {
            lanes old = read(to);
            old.set(0, bits, v.lane(0, bits));
            write(to, old);
        } else {
            write(to, v);
        }
        return 0;
    }

    // A scalar as the routines take it, zeros in the other half: a single twice, as it is the first of a vector on either host.
    static lanes first(const lanes &v, bool wide, bool scalar) {
        return !scalar ? v : lanes(wide ? v.half[0] : v.lane(0, 32) << 32 | v.lane(0, 32), 0);
    }

    u64 sse(u32 what, u32 as) const;                     // `as`: 0 to 3 for ps, pd, ss, sd
    u64 ordered(u64 what) const;
    u64 convert(u64 what) const;
    u64 mmx_convert(u64 what) const;
    u64 round(bool wide, bool scalar) const;
    u64 dot(u32 bits) const;
    u64 pairs(u32 bits, bool subtract, bool alternate) const;
    u64 smallest() const;
    u64 differences() const;
    u64 checksum() const;
    u64 strings(bool lengths, bool mask) const;
    u64 masked_store() const;

    u64 locked() const;
    u64 exchange_and_add() const;
    u64 compare_and_exchange() const;
    u64 compare_and_exchange_two() const;

    u64 done() const;
};

u64 unit::sse(u32 what, u32 as) const {
    const bool scalar = as & 2;
    if (misplaced(from))
        return general_protection_fault;
    const bool wide = as & 1;
    const lanes b = first(read(from), wide, scalar), a = first(read(to), wide, scalar);
    return end(p18_sse_exact(&s, what | (wide ? sse_double : 0) | (scalar ? sse_scalar : 0), a, b), scalar, wide ? 64 : 32);
}

u64 unit::ordered(u64 what) const {
    const bool wide = what & sse_double;
    const lanes b = first(read(from), wide, true), a = first(read(to), wide, true);
    const u64 word = p18_sse_ordered(&s, what, a, b);
    if (raised())
        return simd_floating_point;
    set_flags(s, word);
    return 0;
}

// cvtsi2ss and those to general registers have their integers in 64 bits when the register has.
u64 unit::convert(u64 what) const {
    if (misplaced(from))
        return general_protection_fault;
    const bool wide = what & cvt_from_double, to_wide = what & cvt_to_double, scalar = what & cvt_scalar;
    lanes v = read(from);
    if (from.kind == gpr || (scalar && (what & cvt_from_integer)))
        v = {from.size == 32 ? u64(s64(int(v.half[0]))) : v.half[0], 0};
    if (!wide && to_wide)
        v = {v.half[0] << 32, v.half[0] >> 32 << 32};
    else
        v = first(v, wide, scalar);
    lanes r = p18_sse_convert(&s, what, v);
    if (wide && !to_wide)
        r = {r.half[0] >> 32 | (scalar ? 0 : r.half[1] >> 32 << 32), 0};
    if (to.kind != gpr)
        return end(r, scalar, to_wide ? 64 : 32);
    if (raised())
        return simd_floating_point;
    write(to, r.half[0]);
    return 0;
}

// cvtpi2pd from memory "does not cause a transition to MMX technology and does not take x87 FPU exceptions", p. 927
u64 unit::mmx_convert(u64 what) const {
    const bool enters = !(i.op == op_cvtpi2pd && from.kind == memory);
    if (enters && s.x87_status & x87_es)
        return floating_point_error;
    if (misplaced(from))
        return general_protection_fault;
    lanes v = read(from);
    if (what & cvt_to_double)
        v = {v.half[0] << 32, v.half[0] >> 32 << 32};
    else if (!(what & cvt_from_double))                  // the lower two lanes alone, p. 935
        v.half[1] = 0;
    lanes r = p18_sse_convert(&s, what, v);
    if (raised())
        return simd_floating_point;
    if (what & cvt_from_double)
        r = {r.half[0] >> 32 | r.half[1] >> 32 << 32, 0};
    if (to.kind == mmx_register)
        s.x87[to.reg] = {r.half[0], 0xFFFF};
    else
        write(to, what & cvt_to_double ? r : lanes(r.half[0], s.xmm[to.reg][1]));
    if (enters) {
        s.x87_status &= 0xFFFF & ~u64{0x3800};
        s.x87_tag = 0xFF;
    }
    return 0;
}

u64 unit::round(bool wide, bool scalar) const {
    const operand &b = i.operands[1];
    if (misplaced(b))
        return general_protection_fault;
    return end(p18_sse_round(&s, (u64(i.operands[2].value) & 15) | (wide ? sse_double : 0), first(read(b), wide, scalar)), scalar, wide ? 64 : 32);
}

u64 unit::dot(u32 bits) const {
    const operand &second = i.operands[1];
    const u64 how = u64(i.operands[2].value);
    if (misplaced(second))
        return general_protection_fault;
    lanes a = read(to), b = read(second);
    for (u32 n = 0; n < 128 / bits; n++)
        if (!(how >> (4 + n) & 1)) {
            a.set(n, bits, 0);
            b.set(n, bits, 0);
        }
    lanes r = p18_sse_dot(&s, bits == 64 ? sse_double : 0, in_place(a), in_place(b));
    for (u32 n = 0; n < 128 / bits; n++)
        if (!(how >> n & 1))
            r.set(n, bits, 0);
    return end(r);
}

// haddps and the like take the pairs of the first operand, then those of the second; addsubps (`alternate`) the lanes of both,
// the even ones subtracted.
u64 unit::pairs(u32 bits, bool subtract, bool alternate) const {
    if (misplaced(from))
        return general_protection_fault;
    const lanes a = read(to), b = read(from);
    const u32 n = 128 / bits;
    const u64 what = bits == 64 ? sse_double : 0;
    lanes x = a, y = b;
    if (!alternate) {
        for (u32 k = 0; k < n; k++) {
            const lanes &of = k < n / 2 ? a : b;
            x.set(k, bits, of.lane(2 * k % n, bits));
            y.set(k, bits, of.lane(2 * k % n + 1, bits));
        }
        return end(p18_sse_exact(&s, what | (subtract ? sse_sub : sse_add), x, y));
    }
    // All lanes at once, since #I and #D of one keep back what the others find, p. 290: a difference is the sum with the sign
    // of the second number turned, but for a NaN, which the result shows as it was.
    const u64 sign = u64{1} << (bits - 1), infinity = bits == 64 ? 0x7FF0000000000000 : 0x7F800000;
    for (u32 k = 0; k < n; k += 2)
        if (const u64 v = b.lane(k, bits); (v & ~sign) <= infinity)
            y.set(k, bits, v ^ sign);
    return end(p18_sse_exact(&s, what | sse_add, x, y));
}

u64 unit::smallest() const {                             // phminposuw
    if (misplaced(from))
        return general_protection_fault;
    const lanes v = read(from);
    u32 which = 0;
    for (u32 k = 1; k < 8; k++)
        if (v.lane(k, 16) < v.lane(which, 16))
            which = k;
    write(to, lanes(v.lane(which, 16) | u64{which} << 16, 0));
    return 0;
}

u64 unit::differences() const {                          // mpsadbw
    const operand &second = i.operands[1];
    if (misplaced(second))
        return general_protection_fault;
    const u32 how = u32(i.operands[2].value), first = how & 4, other = (how & 3) * 4;
    const lanes a = read(to), b = read(second);
    lanes r{0, 0};
    for (u32 k = 0; k < 8; k++) {
        u64 sum = 0;
        for (u32 n = 0; n < 4; n++) {
            const u64 x = a.lane(first + k + n, 8), y = b.lane(other + n, 8);
            sum += x < y ? y - x : x - y;
        }
        r.set(k, 16, sum);
    }
    write(to, r);
    return 0;
}

// crc32: the polynomial 11EDC6F41H, bits reflected, p. 910; four bits at a time
u64 unit::checksum() const {
    static constexpr struct table {
        u32 of[16];
        constexpr table() : of() {
            for (u32 k = 0; k < 16; k++) {
                u32 v = k;
                for (u32 n = 0; n < 4; n++)
                    v = v >> 1 ^ (v & 1 ? 0x82F63B78 : 0);
                of[k] = v;
            }
        }
    } four;
    u64 v = read(from).half[0];
    u32 r = u32(s.gpr[to.reg]);
    for (u32 k = 0; k < from.size; k += 4, v >>= 4)
        r = r >> 4 ^ four.of[(r ^ v) & 15];
    s.gpr[to.reg] = r;
    return 0;
}

// pcmpestrm and the like: the lengths in RAX and RDX or up to the first element 0; an index into RCX or a mask into XMM0. The
// second operand need not be aligned.
u64 unit::strings(bool lengths, bool mask) const {
    const operand &second = i.operands[1];
    const u64 how = u64(i.operands[2].value);
    const u64 count = how & 1 ? 8 : 16;
    const xmm b = in_place(read(second)), a = in_place(read(to));
    const auto given = [&](u64 v) {
        const s64 n = i.size == 64 ? s64(v) : s64(int(v));
        const u64 size = n < 0 ? 0 - u64(n) : u64(n);
        return size < count ? size : count;
    };
    const u64 in_a = lengths ? given(s.gpr[0]) : p18_sse_length(how & 1, a);
    const u64 in_b = lengths ? given(s.gpr[2]) : p18_sse_length(how & 1, b);
    const u64 found = p18_sse_strings(how & 0x3F, a, b, in_a, in_b);
    if (!mask) {
        s.gpr[1] = how & 0x40 ? found ? 63 - u64(__builtin_clzll(found)) : count : u64(__builtin_ctzll(found | u64{1} << count));
    } else {
        lanes r{found, 0};
        if (how & 0x40)
            for (u32 k = 0; k < count; k++)
                r.set(k, 128 / u32(count), found >> k & 1 ? ~u64{0} : 0);
        s.xmm[0][0] = r.half[0];
        s.xmm[0][1] = r.half[1];
    }
    set_flags(s, u64{found != 0} << at_cf | (found & 1) << at_of | u64{in_b < count} << at_zf | u64{in_a < count} << at_sf);
    return 0;
}

// maskmovq, maskmovdqu: the bytes whose mask byte has its top bit set go to [RDI], one by one, since the others may not be
// touched; the address need not be aligned, p. 1290. maskmovq makes the transition to MMX also when no byte goes, p. 1292.
u64 unit::masked_store() const {
    const bool is_mmx = to.kind == mmx_register;
    if (is_mmx && s.x87_status & x87_es)
        return floating_point_error;
    const u64 first = base(s, i.segment) + cut(s.gpr[7], i.address_size);
    const lanes v = read(to), mask = read(from);
    for (u32 k = 0; k < (is_mmx ? 8 : 16); k++)
        if (mask.lane(k, 8) & 0x80)
            store<u8>(first + k, u8(v.lane(k, 8)));
    if (is_mmx) {
        s.x87_status &= 0xFFFF & ~u64{0x3800};
        s.x87_tag = 0xFF;
    }
    return 0;
}

// ---- locked

// p18_update has every operand whole, wherever it lies.
u64 unit::locked() const {
    const u32 bits = to.size, bytes = bits / 8;
    if (i.op == op_bts || i.op == op_btr || i.op == op_btc) {
        // a register counts bits from the operand on, both ways
        const s64 n = from.kind == immediate ? s64(u64(from.value) & (bits - 1)) : s64(s.gpr[from.reg] << (64 - bits)) >> (64 - bits);
        const u64 where = base(s, to.segment) + cut(offset(s, w, to) + u64((n >> __builtin_ctz(bits)) * bytes), i.address_size);
        const u32 bit = u32(n) & (bits - 1);
        const u64 one = u64{1} << bit;
        const u64 old = p18_update(&s, where, bytes, u64(i.op == op_bts ? update::bit_or : i.op == op_btr ? update::bit_and : update::bit_xor),
                                   i.op == op_btr ? ~one : one, 0);
        carry(old >> bit & 1);
        return 0;
    }
    const u64 v = i.count > 1 ? value(from) : 1;
    const u64 word = i.op == op_adc || i.op == op_sbb || i.op == op_inc || i.op == op_dec ? flags() : 0, in = word >> at_cf & 1;
    const u64 where = at(to);
    const auto put = [&](update how, u64 by) { return p18_update(&s, where, bytes, u64(how), by, 0); };
    switch (i.op) {
    case op_add: flags(flags_add, put(update::add, v) + v, v, 0); break;
    case op_adc: flags(flags_add, put(update::add, v + in) + v + in, v, in); break;
    case op_sub: flags(flags_sub, put(update::add, 0 - v) - v, v, 0); break;
    case op_sbb: flags(flags_sub, put(update::add, 0 - v - in) - v - in, v, in); break;
    case op_and: flags(flags_result, put(update::bit_and, v) & v, 0, 0); break;
    case op_or: flags(flags_result, put(update::bit_or, v) | v, 0, 0); break;
    case op_xor: flags(flags_result, put(update::bit_xor, v) ^ v, 0, 0); break;
    case op_not: put(update::bit_xor, ~u64{0}); break;
    case op_neg: {
        const u64 old = put(update::negate, 0);
        flags(flags_sub, 0 - old, old, 0);
        break;
    }
    case op_inc:
        flags(flags_add, put(update::add, 1) + 1, 1, 0);
        carry(in);
        break;
    case op_dec:
        flags(flags_sub, put(update::add, ~u64{0}) - 1, 1, 0);
        carry(in);
        break;
    }
    return 0;
}

u64 unit::exchange_and_add() const {                     // the sum last, when both operands are one register
    const u64 v = value(from);
    u64 old;
    if (to.kind != memory) {
        old = value(to);
    } else if (i.prefixes & prefix_lock) {
        old = p18_update(&s, at(to), to.size / 8, u64(update::add), v, 0);
    } else {
        old = number(at(to), to.size);
        number(at(to), to.size, old + v);
    }
    write(from, old);
    if (to.kind != memory)
        write(to, old + v);
    flags(flags_add, old + v, v, 0);
    return 0;
}

// The accumulator is written only when the two differ and the destination only when they do not: a register of 32 bits keeps
// its upper half when it is not.
u64 unit::compare_and_exchange() const {
    const u64 expected = cut(s.gpr[0], to.size), v = value(from);
    u64 old;
    if (to.kind != memory) {
        old = value(to);
    } else if (i.prefixes & prefix_lock) {
        old = p18_update(&s, at(to), to.size / 8, u64(update::compare), v, expected);
    } else {
        old = number(at(to), to.size);
        number(at(to), to.size, old == expected ? v : old);
    }
    old = cut(old, to.size);
    if (old != expected) {
        operand a = from;
        a.reg = 0;
        a.high = 0;
        write(a, old);
    } else if (to.kind != memory) {
        write(to, v);
    }
    flags(flags_sub, expected - old, old, 0);
    return 0;
}

// cmpxchg8b and cmpxchg16b: RDX:RAX is what is expected, RCX:RBX what is put
u64 unit::compare_and_exchange_two() const {
    const u64 where = at(to);
    bool same;
    if (to.size == 64) {
        const u64 expected = u32(s.gpr[0]) | s.gpr[2] << 32;
        const u64 old = p18_update(&s, where, 8, u64(update::compare), u32(s.gpr[3]) | s.gpr[1] << 32, expected);
        same = old == expected;
        if (!same) {
            s.gpr[0] = u32(old);
            s.gpr[2] = old >> 32;
        }
    } else {
        if (where & 15)
            return general_protection_fault;
        // the even register of a pair has the bytes that come first in memory on a big host, the last on a little one
        const u64 low = turned(s.gpr[0]), high = turned(s.gpr[2]), put_low = turned(s.gpr[3]), put_high = turned(s.gpr[1]);
        register u64 even asm("r8"), odd asm("r9");
        register u64 new_even asm("r10"), new_odd asm("r11");
        u64 t;
        asm volatile("sync\n1:\tlqarx 8,0,%[at]\n\t"
                     "xor %[t],8,%[ee]\n\txor 0,9,%[eo]\n\tor. %[t],%[t],0\n\tmr 10,%[pe]\n\tmr 11,%[po]\n\tbeq 2f\n\tmr 10,8\n\tmr 11,9\n"
                     "2:\tstqcx. 10,0,%[at]\n\tbne- 1b\n\tsync" P18_MAPPED("1b") P18_MAPPED("2b")
                     : "=&r"(even), "=&r"(odd), "=&r"(new_even), "=&r"(new_odd), [t] "=&r"(t)
                     : [at] "b"(where), [ee] "r"(little_host ? high : low), [eo] "r"(little_host ? low : high),
                       [pe] "r"(little_host ? put_high : put_low), [po] "r"(little_host ? put_low : put_high)
                     : "r0", "cr0", "memory");
        same = t == 0;
        if (!same) {
            s.gpr[0] = turned(little_host ? odd : even);
            s.gpr[2] = turned(little_host ? even : odd);
        }
    }
    set_flags(s, (flags() & ~u64{1u << at_zf}) | u64{same} << at_zf);
    return 0;
}

// ----

u64 unit::done() const {
    switch (i.op) {
#define FOUR(name, what) \
    case op_##name##ps: return sse(what, 0); \
    case op_##name##pd: return sse(what, 1); \
    case op_##name##ss: return sse(what, 2); \
    case op_##name##sd: return sse(what, 3);
    FOUR(add, sse_add) FOUR(sub, sse_sub) FOUR(mul, sse_mul) FOUR(div, sse_div) FOUR(sqrt, sse_sqrt) FOUR(min, sse_min) FOUR(max, sse_max)
#undef FOUR
    case op_rcpps: return sse(sse_rcp, 0);
    case op_rcpss: return sse(sse_rcp, 2);
    case op_rsqrtps: return sse(sse_rsqrt, 0);
    case op_rsqrtss: return sse(sse_rsqrt, 2);
    case op_cmpps: case op_cmppd: case op_cmpss: case op_cmpsd: {
        const bool wide = i.op == op_cmppd || i.op == op_cmpsd, scalar = i.op == op_cmpss || i.op == op_cmpsd;
        const operand &second = i.operands[1];
        if (misplaced(second))
            return general_protection_fault;
        const lanes b = first(read(second), wide, scalar), a = first(read(to), wide, scalar);
        const u64 what = (sse_compare + (u64(i.operands[2].value) & 7)) | (wide ? sse_double : 0) | (scalar ? sse_scalar : 0);
        return end(p18_sse_exact(&s, what, a, b), scalar, wide ? 64 : 32);
    }
    case op_ucomiss: return ordered(sse_compare);
    case op_comiss: return ordered(sse_compare + 1);
    case op_ucomisd: return ordered(sse_compare | sse_double);
    case op_comisd: return ordered((sse_compare + 1) | sse_double);
    case op_ldmxcsr: {
        const u64 v = load<u32>(at(to));
        if (v > 0xFFFF)
            return general_protection_fault;
        s.mxcsr = v;
        p18_mxcsr_enter(&s);
        return 0;
    }
    case op_stmxcsr: store<u32>(at(to), u32(p18_mxcsr_leave(&s))); return 0;

    case op_cvtps2pd: return convert(cvt_to_double);
    case op_cvtpd2ps: return convert(cvt_from_double);
    case op_cvtss2sd: return convert(cvt_to_double | cvt_scalar);
    case op_cvtsd2ss: return convert(cvt_from_double | cvt_scalar);
    case op_cvtdq2ps: return convert(cvt_from_integer);
    case op_cvtdq2pd: return convert(cvt_from_integer | cvt_to_double);
    case op_cvtps2dq: return convert(cvt_to_integer);
    case op_cvttps2dq: return convert(cvt_to_integer | cvt_truncate);
    case op_cvtpd2dq: return convert(cvt_from_double | cvt_to_integer);
    case op_cvttpd2dq: return convert(cvt_from_double | cvt_to_integer | cvt_truncate);
    case op_cvtsi2ss: return convert(cvt_from_double | cvt_from_integer | cvt_scalar);
    case op_cvtsi2sd: return convert(cvt_from_double | cvt_from_integer | cvt_to_double | cvt_scalar);
    case op_cvtss2si: case op_cvttss2si: case op_cvtsd2si: case op_cvttsd2si:
        return convert(cvt_to_integer | cvt_scalar | (to.size == 64 ? cvt_to_double : 0) |
                       (i.op == op_cvtsd2si || i.op == op_cvttsd2si ? cvt_from_double : 0) |
                       (i.op == op_cvttss2si || i.op == op_cvttsd2si ? cvt_truncate : 0));
    case op_cvtpi2ps: return mmx_convert(cvt_from_integer);
    case op_cvtpi2pd: return mmx_convert(cvt_from_integer | cvt_to_double);
    case op_cvtps2pi: return mmx_convert(cvt_to_integer);
    case op_cvttps2pi: return mmx_convert(cvt_to_integer | cvt_truncate);
    case op_cvtpd2pi: return mmx_convert(cvt_from_double | cvt_to_integer);
    case op_cvttpd2pi: return mmx_convert(cvt_from_double | cvt_to_integer | cvt_truncate);

    case op_addsubps: return pairs(32, false, true);
    case op_addsubpd: return pairs(64, false, true);
    case op_haddps: return pairs(32, false, false);
    case op_haddpd: return pairs(64, false, false);
    case op_hsubps: return pairs(32, true, false);
    case op_hsubpd: return pairs(64, true, false);
    case op_roundps: return round(false, false);
    case op_roundpd: return round(true, false);
    case op_roundss: return round(false, true);
    case op_roundsd: return round(true, true);
    case op_dpps: return dot(32);
    case op_dppd: return dot(64);
    case op_phminposuw: return smallest();
    case op_mpsadbw: return differences();
    case op_crc32: return checksum();
    case op_pcmpestrm: return strings(true, true);
    case op_pcmpestri: return strings(true, false);
    case op_pcmpistrm: return strings(false, true);
    case op_pcmpistri: return strings(false, false);
    case op_maskmovq: case op_maskmovdqu: return masked_store();

    case op_cpuid: p18_cpuid(&s); return 0;
    case op_rdtscp: {                                    // after all before it, loads too, p. 1848
        const u64 thread = p18_thread_number(&s);
        asm volatile("sync\n\tisync" : : : "memory");
        const u64 now = __builtin_ppc_get_timebase();
        s.gpr[0] = u32(now);
        s.gpr[2] = now >> 32;
        s.gpr[1] = thread;
        return 0;
    }
    case op_fxsave: case op_fxsave64: case op_fxrstor: case op_fxrstor64: {      // p. 1117, 1122
        const u64 where = at(to);
        if (where & 15)
            return general_protection_fault;
        if (i.op == op_fxsave || i.op == op_fxsave64) {
            p18_fxsave(&s, where, i.op == op_fxsave64, 16);
            return 0;
        }
        if (load<u32>(where + 24) > 0xFFFF)              // a reserved bit of MXCSR
            return general_protection_fault;
        p18_fxrstor(&s, where, i.op == op_fxrstor64, 16);
        return 0;
    }
    case op_mov:                                         // into a segment register
        p18_load_segment(&s, to.reg, from.kind == memory ? load<u16>(at(from)) : cut(s.gpr[from.reg], 16));
        return 0;
    case op_syscall:                                     // p. 1988
        s.gpr[11] = s.other_flags | flags();
        s.gpr[1] = w.next;
        return p18_syscall(&s);

    case op_xadd: return exchange_and_add();
    case op_cmpxchg: return compare_and_exchange();
    case op_cmpxchg8b: case op_cmpxchg16b: return compare_and_exchange_two();
    default: return locked();
    }
}

}  // namespace

extern "C" u64 p18_jit_instruction(state *s, const whole_instruction *w) {
    const insn &i = w->x;
    if (i.family == family_x87 || i.family == family_x87_trans)
        return whole_x87(*s, *w);
    return unit{*s, *w, i, i.operands[0], i.operands[i.count ? i.count - 1 : 0]}.done();
}

}  // namespace p18
