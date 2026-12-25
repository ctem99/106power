// xadd, cmpxchg, the fences and what has a lock prefix. Page numbers are those of the PDF of Intel's combined manual, 325462.
//
// A locked instruction is one loop on a reservation, between two syncs, as in lift/atomics.cpp: all it does with the number
// stands between the load and the store. An address that is no multiple of the size goes to the routine that does the
// instruction whole. The flags from before are in the state block then, as the loop may fault at its second turn, too, when
// the registers for the new ones are written already.
#include "maker.h"

namespace p18 {

// ---- the loop

// The address in one register; of the temporaries only the first `kept` are still needed beside it.
void maker::hold(place p, u32 bits, u32 kept) {
    u32 r = single(p);
    const u32 first = first_temporary + kept;
    if (r >= first && r <= last_temporary) {
        if (r != first)
            mr(c, first, r);
        r = first;
        temporaries = kept + 1;
    } else {
        temporaries = kept;
    }
    held = r;
    if (bits > 8) {
        andi_(c, 0, r, bits / 8 - 1);
        seldom(stub::seldom, is_eq, false);
    }
}

void maker::reserve(u32 bits, u32 to) {
    const u32 raw = c.little || bits == 8 || bits == 64 ? to : 0;
    sync(c);
    again = c.at;
    fault();
    bits == 8 ? lbarx(c, raw, 0, held) : bits == 16 ? lharx(c, raw, 0, held) : bits == 32 ? lwarx(c, raw, 0, held) : ldarx(c, raw, 0, held);
    if (!c.little && bits > 8)
        swap(bits, to, raw);
}

void maker::commit(u32 bits, u32 from) {
    const u32 before = temporaries;
    u32 raw = from;
    if (!c.little && bits > 8) {
        raw = bits == 64 ? temporary() : 0;
        swap(bits, raw, from);
    }
    fault();
    bits == 8 ? stbcx_(c, raw, 0, held) : bits == 16 ? sthcx_(c, raw, 0, held) : bits == 32 ? stwcx_(c, raw, 0, held) : stdcx_(c, raw, 0, held);
    bc(c, is_eq, false, again);
    sync(c);
    open = 0;
    temporaries = before;
}

// A number in memory that is changed: where it is, the number from there, the new one to there.
place maker::update_at(const operand &o) {
    if (!(i->prefixes & prefix_lock))
        return address_of(o);
    spill();
    const u32 kept = temporaries;
    hold(address_of(o), o.size, kept);
    return {};
}
void maker::update_load(u32 bits, u32 to, place p) { i->prefixes & prefix_lock ? reserve(bits, to) : guest_load(bits, to, p); }
void maker::update_store(u32 bits, u32 from, place p) { i->prefixes & prefix_lock ? commit(bits, from) : guest_store(bits, from, p); }

// ----

namespace {

constexpr u32 equal = 4 + is_eq;                         // of the condition register's field 1, which stdcx. leaves alone

// The sum last, when both operands are one register, p. 2860.
bool exchange_and_add(maker &m) {
    code &c = m.c;
    const operand &to = m.i->operands[0], &from = m.i->operands[1];
    const u32 size = m.i->size;
    const bool in_memory = to.kind == memory;
    place p{};
    u32 old, sum;
    if (in_memory) {
        p = m.update_at(to);
        old = m.slot_or_temporary();
        sum = m.slot_or_temporary();
        const u32 by = m.read_register(from);
        m.update_load(size, old, p);
        add(c, sum, old, by);
        m.update_store(size, sum, p);
    } else {
        const u32 a = m.read_register(to), by = m.read_register(from);
        old = m.slot_or_temporary();
        sum = m.slot_or_temporary();
        mr(c, old, a);
        add(c, sum, a, by);
    }
    m.replace();
    if (m.live_after)
        m.flags = {made::add, u8(size), true, false, false, source::of(sum), source::of(old, in_memory && size <= 32), source::of_number(0),
                   source::of_number(0)};
    m.write(from, old, in_memory && size <= 32);
    if (!in_memory)
        m.write(to, sum);
    return true;
}

// The accumulator is written only when the two differ and the destination only when they do not: a register of 32 bits keeps
// its upper half when it is not. In memory the old number is written back then, p. 898.
bool compare_and_exchange(maker &m) {
    code &c = m.c;
    const operand &to = m.i->operands[0], &from = m.i->operands[1];
    const u32 size = m.i->size;
    const bool in_memory = to.kind == memory;
    place p{};
    if (in_memory)
        p = m.update_at(to);
    const u32 old = m.slot_or_temporary();
    if (!in_memory) {
        const source s = m.read(to);
        m.zeros(s.reg, size, s.clean, old);
        if (old != s.reg && s.reg < first_guest)
            m.temporaries--;
    }
    const u32 expected = m.zeros(rax, size, m.clean(rax, size)), put = m.temporary();
    bool is_clean;
    u32 by = m.read_register(from, &is_clean);
    if (in_memory) {
        m.update_load(size, old, p);
        cmpld(c, 1, old, expected);
        isel(c, put, by, old, equal);
        m.update_store(size, put, p);
    } else {
        cmpld(c, 1, old, expected);
        if (size == 32)
            by = m.zeros(by, 32, is_clean);
        isel(c, put, by, size < 32 ? old : host_of(to.reg), equal);
    }
    m.replace();
    if (m.live_after) {
        const u32 r = m.slot();
        subf(c, r, old, expected);
        m.flags = {made::sub, u8(size), true, false, false, source::of(r), source::of(old, size <= 32), source::of_number(0), source::of_number(0)};
    }
    if (size == 32 && !m.clean(rax, 32)) {
        m.writing(rax);
        isel(c, rax, rax, old, equal);
    } else {
        m.write_guest(0, size, old, size <= 32);
    }
    if (in_memory)
        return true;
    if (size < 32) {
        m.write(to, put);
    } else if (host_of(to.reg) != rax || size == 32) {
        const u32 r = host_of(to.reg);
        const bool was = m.clean(r, 32);
        m.writing(r);
        mr(c, r, put);
        if (size == 32 && was)
            m.used_as(32, r);
    } else {
        m.writing(rax);
        mr(c, rax, put);
    }
    return true;
}

// ZF alone is written: it is taken out of the six before, if one of the others is needed
void set_zero_flag(maker &m) {
    code &c = m.c;
    const u32 r = m.slot(), t = m.temporary();
    if (m.live_flags & ~zf) {
        ld(c, r, __builtin_offsetof(state, flag_bits), state_register);
        andi_(c, r, r, u32(six_flags & ~zf));
    } else {
        li(c, r, 0);
    }
    ori(c, t, r, zf);
    isel(c, r, t, r, equal);
    m.set_word(r);
}

// RDX:RAX is what is expected, RCX:RBX what is put, p. 900. Locked without the prefix, too: nobody can tell.
bool compare_and_exchange_two(maker &m) {
    code &c = m.c;
    const operand &to = m.i->operands[0];
    if (m.live_flags & ~zf)
        m.word();                                        // all six in one word, which goes to the state block
    m.spill();
    m.taken = 0;
    if (to.size == 64) {
        m.hold(m.address_of(to), 64);
        const u32 expected = m.temporary(), put = m.temporary(), old = m.slot(), now = m.slot();
        mr(c, expected, rax);
        rldimi(c, expected, rdx, 32, 0);
        mr(c, put, host_of(3));
        rldimi(c, put, rcx, 32, 0);
        m.reserve(64, old);
        cmpld(c, 1, old, expected);
        isel(c, now, put, old, equal);
        m.commit(64, now);
        m.replace();
        clear_above(c, expected, old, 32);
        srdi(c, put, old, 32);
        m.writing(rax);
        m.writing(rdx);
        isel(c, rax, rax, expected, equal);
        isel(c, rdx, rdx, put, equal);
    } else {
        // the even register of a pair has the bytes that come first in memory on a big host, the last on a little one
        enum : u32 { old = 4, now = 6, expected = 8, other = 9, put = 10, scratch = 12 };
        const u32 low = c.little ? 1 : 0, high = 1 - low;
        m.hold(m.address_of(to), 8);
        andi_(c, 0, m.held, 15);
        m.trap_if(is_eq, false, 13);
        m.temporaries = 1;                               // r3, and r4 is for swap()
        m.turn(64, expected + low, rax);
        m.turn(64, expected + high, rdx);
        m.turn(64, put + low, host_of(3));
        m.turn(64, put + high, rcx);
        static_assert(other == expected + 1);
        sync(c);
        m.again = c.at;
        m.fault();
        lqarx(c, old, 0, m.held);
        xor_(c, 0, old, expected);
        xor_(c, scratch, old + 1, other);
        or_(c, 0, 0, scratch);
        cmpdi(c, 1, 0, 0);
        isel(c, now, put, old, equal);
        isel(c, now + 1, put + 1, old + 1, equal);
        m.fault();
        stqcx_(c, now, 0, m.held);
        bc(c, is_eq, false, m.again);
        sync(c);
        m.open = 0;
        m.replace();
        m.temporaries = 5;                               // r8 is for swap()
        m.turn(64, now, old + low);
        m.turn(64, now + 1, old + high);
        m.writing(rax);
        m.writing(rdx);
        isel(c, rax, rax, now, equal);
        isel(c, rdx, rdx, now + 1, equal);
    }
    m.temporaries = 0;
    m.taken = 0;
    if (m.live_after)
        set_zero_flag(m);
    return true;
}

}  // namespace

bool maker::atomics() {
    switch (i->op) {
    case op_xchg:
        return moves();
    case op_xadd:
        return exchange_and_add(*this);
    case op_cmpxchg:
        return compare_and_exchange(*this);
    case op_cmpxchg8b:
    case op_cmpxchg16b:
        return compare_and_exchange_two(*this);
    case op_bts:
    case op_btr:
    case op_btc:
        return shifts();
    case op_add:
    case op_adc:
    case op_sub:
    case op_sbb:
    case op_and:
    case op_or:
    case op_xor:
    case op_inc:
    case op_dec:
    case op_neg:
    case op_not:
        return arithmetic();
    case op_mfence:
        sync(c);
        open = 0;
        return true;
    case op_lfence:                                      // loads are in order already, and so are stores: those x86 leaves
    case op_sfence:                                      // free, the non-temporal ones, are written as plain ones
        return true;
    }
    return by_routine();
}

}  // namespace p18
