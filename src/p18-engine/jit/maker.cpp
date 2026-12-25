// A region of the JIT: from the decoder's records to instructions, in one pass forwards after one that finds which flags
// are needed.
#include "maker.h"

namespace p18 {

constexpr s64 at_rip = __builtin_offsetof(state, rip);
constexpr u32 open_stores = 1, open_loads = 6, no_sync_yet = 4;

// ---- registers

u32 maker::temporary() {
    if (temporaries > last_temporary - first_temporary) {
        wrong = true;
        return first_temporary;
    }
    return first_temporary + temporaries++;
}

u32 maker::slot() {
    for (bool again = false;; again = true) {
        u32 used = taken;
        if (flags.kind != made::in_state)
            used |= 1u << flags.result.reg | 1u << flags.operand.reg | 1u << flags.bits.reg | 1u << flags.first.reg;
        for (u32 r = first_slot; r <= last_slot; r++)
            if (!(used >> r & 1)) {
                taken |= 1u << r;
                return r;
            }
        if (again || flags.kind == made::in_state) {
            wrong = true;
            return first_slot;
        }
        spill();
    }
}

void maker::writing(u32 reg) {
    short_registers &= ~(1u << reg);
    zero_registers &= ~(1u << reg);
    if (reg == rax || reg == rdx)
        extended = 0;
    if (flags.kind == made::in_state)
        return;
    u32 copy = 0;
    source *const all[] = {&flags.result, &flags.operand, &flags.bits, &flags.first};
    for (source *s : all) {
        if (s->reg != reg)
            continue;
        if (flags.stored) {
            flags.kind = made::in_state;
            return;
        }
        if (!copy) {
            copy = slot();
            if (flags.kind == made::in_state)            // there was no room, and it was stored
                return;
            mr(c, copy, reg);
        }
        s->reg = u8(copy);
    }
}

void maker::used_as(u32 bits, u32 reg) {
    if (bits == 32)
        short_registers |= 1u << reg;
}

u32 maker::zeros(u32 reg, u32 bits, bool clean_, u32 to) {
    if (clean_ || bits == 64 || (reg >= first_guest && clean(reg, bits))) {
        if (to && to != reg)
            mr(c, to, reg);
        return to ? to : reg;
    }
    if (!to)
        to = temporary();
    clear_above(c, to, reg, bits);
    return to;
}

u32 maker::signs(u32 reg, u32 bits, u32 to) {
    if (bits == 64) {
        if (to && to != reg)
            mr(c, to, reg);
        return to ? to : reg;
    }
    if (!to)
        to = temporary();
    if (bits == 32)
        extsw(c, to, reg);
    else if (bits == 16)
        extsh(c, to, reg);
    else
        extsb(c, to, reg);
    return to;
}

void maker::add_constant(u32 to, u32 from, s64 number) {
    const s64 upper = (number + 0x8000) >> 16;
    if (number == 0) {
        if (to != from)
            mr(c, to, from);
    } else if (number == short(number)) {
        addi(c, to, from, number);
    } else if (upper == short(upper)) {
        addis(c, to, from, upper);
        if (number & 0xFFFF)
            addi(c, to, to, number);
    } else {
        constant(c, 0, u64(number));
        add(c, to, from, 0);
    }
}

void maker::move_bit(u32 to, u32 from, u32 at, u32 place) {
    if (at < 32) {
        rlwinm(c, to, from, (place - at) & 31, 31 - place, 31 - place);
        return;
    }
    rldicl(c, to, from, 64 - at, 63);
    if (place)
        sldi(c, to, to, place);
}

void maker::insert_bit(u32 to, u32 from, u32 at, u32 place) {
    if (at >= 32) {
        rldicl(c, 0, from, 64 - at, 63);
        from = 0;
        at = 0;
    }
    rlwimi(c, to, from, (place - at) & 31, 31 - place, 31 - place);
}

// ---- operands

source maker::read(const operand &o, u32 to) {
    if (o.kind == immediate)
        return source::of_number(int(o.value));
    if (o.kind == gpr) {
        const u32 r = host_of(o.reg);
        if (!o.high)
            return source::of(r, clean(r, o.size));
        if (!to)
            to = temporary();
        rldicl(c, to, r, 56, 56);
        return source::of(to, true);
    }
    const place p = address_of(o);
    if (!to)
        to = temporary();
    guest_load(o.size, to, p);
    return source::of(to, true);
}

u32 maker::read_register(const operand &o, bool *clean_) {
    source s = read(o);
    if (!s.reg) {
        s = source::of(temporary(), o.size == 64);
        constant(c, s.reg, u64(o.value));
    }
    if (clean_)
        *clean_ = s.clean;
    return s.reg;
}

void maker::write_guest(u32 guest, u32 bits, u32 reg, bool clean_) {
    const u32 to = host_of(guest);
    const bool is_short = clean_ || (reg >= first_guest && clean(reg, 32));
    writing(to);
    if (bits == 64) {
        if (to != reg)
            mr(c, to, reg);
    } else if (bits == 32) {
        if (!is_short)
            clear_above(c, to, reg, 32);
        else if (to != reg)
            mr(c, to, reg);
        used_as(32, to);
    } else {
        rldimi(c, to, reg, 0, 64 - bits);
    }
}

void maker::write(const operand &o, u32 reg, bool clean_) {
    if (o.kind == memory) {
        guest_store(o.size, reg, address_of(o));
    } else if (o.high) {
        writing(host_of(o.reg));
        rldimi(c, host_of(o.reg), reg, 8, 48);
    } else {
        write_guest(o.reg, o.size, reg, clean_);
    }
}

// ---- memory

static u32 log2_of(u32 n) { return u32(__builtin_ctz(n)); }

u32 maker::sum(const operand &o, u32 to, s64 more) {
    if (!to)
        to = temporary();
    s64 d = o.value + more;
    const bool cut = i->address_size == 32;
    const bool has_base = o.reg != no_register && o.reg != base_rip, has_index = o.index != no_register;
    if (!has_base && !has_index) {
        d += o.reg == base_rip ? s64(next) : 0;
        constant(c, to, cut ? u64(u32(d)) : u64(d));
        return to;
    }
    u32 at = has_base ? host_of(o.reg) : host_of(o.index);
    bool is_clean = clean(at, 32) && !(has_base && has_index);
    if (has_index && o.scale > 1) {
        is_clean = false;
        if (has_base) {
            sldi(c, 0, host_of(o.index), log2_of(o.scale));
            add(c, to, at, 0);
        } else {
            sldi(c, to, at, log2_of(o.scale));
        }
        at = to;
    } else if (has_base && has_index) {
        add(c, to, at, host_of(o.index));
        at = to;
    }
    if (d || !cut || is_clean)
        add_constant(to, at, d);
    else
        clear_above(c, to, at, 32);
    if (cut && d)
        clear_above(c, to, to, 32);
    return to;
}

place maker::address_of(const operand &o, s64 more) {
    const s64 d = o.value + more;
    const bool has_base = o.reg != no_register && o.reg != base_rip, has_index = o.index != no_register, small = d == short(d);
    place p{0, 0, false, 0};
    if (i->address_size == 32 && has_base && !has_index && !d && clean(host_of(o.reg), 32)) {
        p.b = u8(host_of(o.reg));
    } else if (i->address_size == 32 || !has_base || !small) {
        p.b = u8(sum(o, 0, more));
    } else if (!has_index) {
        const u32 r = host_of(o.reg);
        if (!d) {
            p.b = u8(r);
        } else if (o.size == 8 && !based(o)) {
            return {u8(r), 0, true, short(d)};
        } else {
            p = at_register(r, d);
        }
    } else {
        u32 x = host_of(o.index);
        if (o.scale > 1 || d) {
            const u32 t = temporary();
            if (o.scale > 1) {
                sldi(c, t, x, log2_of(o.scale));
                x = t;
            }
            add_constant(t, x, d);
            x = t;
        }
        p = {u8(host_of(o.reg)), u8(x), false, 0};
    }
    if (based(o)) {
        const u32 t = temporary();
        ld(c, t, base_of(o), state_register);
        if (p.a)
            add(c, t, t, p.a);
        p.a = u8(t);
    }
    return p;
}

place maker::at_register(u32 reg, s64 more) {
    if (!more)
        return {0, u8(reg), false, 0};
    const u32 t = temporary();
    li(c, t, more);
    return {u8(reg), u8(t), false, 0};
}

u32 maker::single(place p) {
    if (!p.a && !p.near)
        return p.b;
    const u32 t = temporary();
    if (p.near)
        addi(c, t, p.a, p.d);
    else
        add(c, t, p.a, p.b);
    return t;
}

// As the translator puts them (lift/memory.cpp): x86 lets only a store be overtaken, by a later load.
void maker::order_access(bool store_) {
    if (j.opt.accesses == order::sao)
        return;
    if (!store_ && j.opt.accesses == order::barrier_strict && (open & no_sync_yet)) {
        sync(c);
        open = 0;
    } else if ((open & 2) || ((open & open_stores) && store_)) {
        lwsync(c);
        open &= no_sync_yet;
    }
    open |= store_ ? open_stores : open_loads;
}

void maker::fault() {
    auto same = [](const record &a, const record &b_) {
        auto equal = [](const source &x, const source &y) { return x.reg == y.reg && x.number == y.number; };
        return a.kind == b_.kind && (a.kind == made::in_state || (a.size == b_.size && a.has_result == b_.has_result && a.stored == b_.stored &&
               equal(a.result, b_.result) && equal(a.operand, b_.operand) && equal(a.bits, b_.bits) && equal(a.first, b_.first)));
    };
    if (!j.nrecords || !same(j.records[j.nrecords - 1], flags)) {
        if (j.nrecords == j.most_records) {
            c.full = true;
            return;
        }
        j.records[j.nrecords++] = flags;
    }
    if (j.nfaults == j.most_faults) {
        c.full = true;
        return;
    }
    j.faults[j.nfaults++] = {c.at, j.nrecords - 1, pc};
}

void maker::guest_load(u32 bits, u32 to, place p) {
    order_access(false);
    fault();
    if (p.near)
        lbz(c, to, p.d, p.a);
    else if (bits == 8)
        lbzx(c, to, p.a, p.b);
    else if (bits == 16)
        c.little ? lhzx(c, to, p.a, p.b) : lhbrx(c, to, p.a, p.b);
    else if (bits == 32)
        c.little ? lwzx(c, to, p.a, p.b) : lwbrx(c, to, p.a, p.b);
    else
        c.little ? ldx(c, to, p.a, p.b) : ldbrx(c, to, p.a, p.b);
}

void maker::guest_store(u32 bits, u32 from, place p) {
    order_access(true);
    fault();
    if (p.near)
        stb(c, from, p.d, p.a);
    else if (bits == 8)
        stbx(c, from, p.a, p.b);
    else if (bits == 16)
        c.little ? sthx(c, from, p.a, p.b) : sthbrx(c, from, p.a, p.b);
    else if (bits == 32)
        c.little ? stwx(c, from, p.a, p.b) : stwbrx(c, from, p.a, p.b);
    else
        c.little ? stdx(c, from, p.a, p.b) : stdbrx(c, from, p.a, p.b);
}

void maker::swap(u32 bits, u32 to, u32 from) {
    auto swap_32 = [&](u32 a, u32 s) {
        rlwinm(c, a, s, 8, 0, 31);
        rlwimi(c, a, s, 24, 0, 7);
        rlwimi(c, a, s, 24, 16, 23);
    };
    if (bits == 16) {
        rlwinm(c, to, from, 24, 24, 31);
        rlwimi(c, to, from, 8, 16, 23);
    } else if (bits == 32) {
        swap_32(to, from);
    } else if (bits == 64) {
        const u32 t = temporary();
        srdi(c, 0, from, 32);
        swap_32(t, from);
        swap_32(to, 0);
        rldimi(c, to, t, 32, 0);
        temporaries--;
    } else {
        mr(c, to, from);
    }
}

void maker::turn(u32 bits, u32 to, u32 from) { swap(c.little ? 8 : bits, to, from); }

void maker::push(u32 bits, u32 reg) {
    guest_store(bits, reg, at_register(rsp, -s64(bits / 8)));
    writing(rsp);
    addi(c, rsp, rsp, -s64(bits / 8));
}

// ---- the way out

void maker::set_rip(u64 at) {
    constant(c, 0, at);
    std(c, 0, at_rip, state_register);
}

void maker::jump(u64 target, door to) {
    if (njumps == most_stubs) {
        wrong = true;
        return;
    }
    jumps[njumps++] = {target, c.at, 0, to};
    to == door::called ? bl(c, c.at) : b(c, c.at);       // to its stub, or to the region
}

void maker::leave_region(u64 target) {
    store(flags);
    jump(target, target <= pc ? door::polled : door::inner);
    ended = true;
}

void maker::leave_frame() {
    addi(c, 1, 1, frame_size);
    ld(c, 0, 16, 1);
    mtlr(c, 0);
    blr(c);
}

stub &maker::otherwise(enum stub::kind what, u32 bit, bool when, u64 target) {
    if (nstubs == most_stubs) {
        wrong = true;
        nstubs--;
    }
    stub &s = stubs[nstubs++];
    s = {what, 0, 0, 0, 0, c.at, c.at + 1, target, pc, flags};
    bc(c, bit, when, c.at);
    return s;
}

void maker::branch(condition taken_, u64 target) {
    if (target <= pc) {                                  // a loop: the way back is the straight one
        otherwise(stub::go, taken_.bit, !taken_.when, next);
        leave_region(target);
    } else {
        otherwise(stub::go, taken_.bit, taken_.when, target);
    }
}

void maker::write_stubs() {
    for (u32 n = 0; n < nstubs; n++) {
        const stub s = stubs[n];
        if (!reaches(s.from, c.at)) {
            wrong = true;
            return;
        }
        if (!c.full) {
            const u32 old = c.base[s.from];
            c.base[s.from] = (old & 0xFFFF0003) | ((c.at - s.from) << 2 & 0xFFFC);
        }
        temporaries = taken = 0;
        condition_held = false;
        pc = s.pc;
        flags = s.flags;
        switch (s.what) {
        case stub::go:
            leave_region(s.target);
            break;
        case stub::trap:
            store(flags);
            set_rip(pc);
            li(c, 4, s64(s.target));
            li(c, 5, 0);
            bl(c, j.at.trap);
            b(c, j.at.leave);
            break;
        case stub::drop:
            b(c, j.at.drop);
            break;
        case stub::elsewhere:
            bl(c, j.at.elsewhere);
            b(c, s.back);
            break;
        case stub::exchange:
            set_rip(pc);
            mr(c, 9, s.at);
            mr(c, 7, s.value);
            mr(c, 4, 9);
            li(c, 5, s.size / 8);
            li(c, 6, s64(update::put));
            li(c, 8, 0);
            bl(c, j.at.update);
            if (s.to != 3)
                mr(c, s.to, 3);
            b(c, s.back);
            break;
        case stub::divide:
            mr(c, 4, s.value);
            li(c, 5, s.size);
            bl(c, j.at.divide);
            cmpldi(c, 0, 3, 0);
            bc(c, is_eq, true, s.back);
            set_rip(pc);
            li(c, 4, 0);
            li(c, 5, 0);
            bl(c, j.at.trap);
            b(c, j.at.leave);
            break;
        case stub::product:
        case stub::root:
        case stub::loaded_zero:
        case stub::stored_zero:
        case stub::small:
            if (s.what == stub::product || s.what == stub::root)
                bc(c, zeros_allowed(s), false, s.back);
            else
                bc(c, x87_goes_on(s), true, s.back);
            [[fallthrough]];
        case stub::seldom:
            store(flags);
            constant(c, 4, s.target);
            b(c, j.at.seldom);
            break;
        case stub::changed:
            constant(c, 3, address);
            b(c, j.at.changed);
            break;
        }
    }
    for (u32 n = 0; n < njumps; n++) {                   // where the jumps go until they are linked, and again after a drop
        jumps[n].stub = c.at;
        if (!c.full)
            c.base[jumps[n].word] = branch_word(jumps[n].word, c.at, jumps[n].to == door::called);
        constant(c, 3, jumps[n].target);
        b(c, jumps[n].to == door::called ? j.at.call_address : j.at.jump_address);
    }
}

// ---- the region

static u64 target_of(const insn &x, u64 next) {
    const u64 at = next + u64(x.operands[0].value);
    return x.size == 64 ? at : at & ((u64{1} << x.size) - 1);
}

static bool is_condition(const insn &x) {
    return (x.op >= op_jo && x.op <= op_jg) || x.op == op_loop || x.op == op_loope || x.op == op_loopne || x.op == op_jcxz ||
           x.op == op_jecxz || x.op == op_jrcxz;
}

flag_use use_of(const insn &x) {
    constexpr u32 all = u32(six_flags);
    flag_use u{0, 0, false, true};
    for (u32 k = 0; k < x.count; k++) {
        const u32 kind = x.operands[k].kind;
        u.whole |= kind == memory && x.op != op_lea;
        u.whole |= kind == mmx_register;                 // #MF
        u.known &= kind != control_register && kind != debug_register && kind != far_pointer;
    }
    const bool counted = x.count > 1 && x.operands[x.count - 1].kind == immediate;
    const u32 n = counted ? u32(x.operands[x.count - 1].value) & (x.size == 64 ? 63 : 31) : 0;
    switch (x.family) {
    case family_moves:
    case family_atomics:
        if (x.op == op_xadd || x.op == op_cmpxchg)
            u.writes = all;
        else if (x.op == op_cmpxchg8b || x.op == op_cmpxchg16b)
            u.writes = zf;
        if (x.op >= op_cmovo && x.op <= op_cmovg)
            u.reads = read_by_condition(x.op - op_cmovo);
        else if (x.op >= op_seto && x.op <= op_setg)
            u.reads = read_by_condition(x.op - op_seto);
        else if (x.op == op_push || x.op == op_pop)
            u.whole = true;
        break;
    case family_arithmetic:
        switch (x.op) {
        case op_adc:
        case op_sbb:
            u.reads = cf;
            [[fallthrough]];
        case op_add:
        case op_sub:
        case op_cmp:
        case op_and:
        case op_or:
        case op_xor:
        case op_test:
        case op_neg:
            u.writes = all;
            break;
        case op_inc:
        case op_dec:
            u.writes = all & ~cf;
            break;
        case op_not:
            break;
        case op_lahf:
            u.reads = all & ~of;
            break;
        case op_sahf:
            u.writes = all & ~of;
            break;
        case op_cmc:
            u.reads = cf;
            [[fallthrough]];
        case op_clc:
        case op_stc:
            u.writes = cf;
            break;
        case op_pushfw:
        case op_pushfq:
        case op_popfw:
        case op_popfq:
            u.whole = true;
            break;
        default:
            u.known = false;
        }
        break;
    case family_shifts:
        switch (x.op) {
        case op_shl:
        case op_shr:
        case op_sar:
        case op_shld:
        case op_shrd:
            u.writes = n ? all : 0;
            break;
        case op_rcl:
        case op_rcr:
            u.reads = cf;
            [[fallthrough]];
        case op_rol:
        case op_ror:
            u.writes = n == 1 ? cf | of : n ? u32{cf} : 0;
            break;
        case op_bt:
        case op_bts:
        case op_btr:
        case op_btc:
            u.writes = cf;
            break;
        case op_bsf:
        case op_bsr:
        case op_popcnt:
            u.writes = all;
            break;
        default:
            u.known = false;
        }
        break;
    case family_muldiv:
        if (x.op == op_mul || x.op == op_imul)
            u.writes = all;
        else
            u.whole = true;
        break;
    case family_strings:
        u.whole = x.op != op_cld && x.op != op_std;
        break;
    case family_control:
        u.whole = true;
        u.known &= x.op == op_jmp || x.op == op_call || x.op == op_ret || x.op == op_enter || x.op == op_leave || is_condition(x);
        break;
    case family_misc:
        switch (x.op) {
        case op_nop:                                     // the address is not used, or used as a hint
        case op_prefetchnta:
        case op_prefetcht0:
        case op_prefetcht1:
        case op_prefetcht2:
        case op_prefetchw:
            u.whole = false;
            break;
        case op_endbr32:
        case op_endbr64:
        case op_pause:
        case op_rdtsc:
            break;
        default:
            u.whole |= x.op != op_mov || x.operands[0].kind == segment_register;
        }
        break;
    case family_sse_int:
    case family_sse3:
    case family_sse4:
    case family_mmx:
        u.whole |= left_to_routine(x.op) || of_pairs(x.op) || x.op == op_emms;
        if (x.op == op_ptest)
            u.writes = all;
        break;
    case family_sse_fp:
    case family_sse_cvt:
    case family_x87:
    case family_x87_trans:
        u.whole = true;
        break;
    default:
        u.known = false;
    }
    return u;
}

// Whether an instruction may write memory; true for some that only read theirs.
static bool may_write(const insn &x) {
    switch (x.op) {
    case op_push: case op_pushfw: case op_pushfq: case op_enter: case op_maskmovdqu: case op_maskmovq:
        return true;
    case op_xchg:
        return x.operands[0].kind == memory || x.operands[1].kind == memory;
    }
    const string_kind what = string_kind_of(x.op);
    return what == string_kind::movs || what == string_kind::stos || (x.count && x.operands[0].kind == memory);
}

// The region goes on to the next jump that is not conditional, to a conditional one backwards, or to `most` instructions. It
// ends before a loop's first instruction when the loop would begin inside it, so that the loop is a region of its own.
void maker::read_code(u32 most, watched watch) {
    count = span = 0;
    pcs[0] = address;
    u32 last_condition = 0;
    for (bool more = true; more && count < most;) {
        insn &x = list[count];
        const u64 at = pcs[count];
        u32 have = 0;
        u8 *const here = bytes + (at - address);
        while (have < 15) {                              // all is made of this copy, whatever the memory has a moment later
            u32 available = 0;
            const u8 *more = j.guest.bytes(j.guest.context, at + have, &available);
            if (!more || !available)
                break;
            for (; available && have < 15; available--)
                here[have++] = *more++;
        }
        if (have) {
            decode(here, have, mode_64, &x);
        } else {
            x.exception = more_bytes;
            x.length = 0;
        }
        pcs[++count] = at + x.length;
        if (x.exception != none || !use_of(x).known) {
            j.lacks = x.exception == none ? x.family : u32(families);
            if (count > 1 && (x.exception == none || x.exception == more_bytes))
                count--;                                 // a region of its own
            else if (x.exception != none)
                span = u32(at - address) + have;
            return;
        }
        if (x.op == op_jmp || x.op == op_call || x.op == op_ret || x.op == op_cpuid || ends_region(x.op))
            more = false;                                // cpuid: behind it a program finds code that another thread has written
        if (watch == watched::at_stores && may_write(x))
            more = false;
        if (is_condition(x))
            last_condition = count;
        if ((is_condition(x) || x.op == op_jmp) && x.operands[0].kind == relative) {
            const u64 to = target_of(x, pcs[count]);
            if (to > at)
                continue;
            more = false;
            for (u32 k = 1; k < count; k++)
                if (pcs[k] == to) {
                    count = k;
                    break;
                }
        }
    }
    if (count == most_instructions && last_condition >= most_instructions / 4)
        count = last_condition;                          // where code is likely to go two ways in any case
}

void maker::find_live() {
    constexpr u32 all = u32(six_flags);
    u32 l = all;
    for (u32 k = count; k--;) {
        const insn &x = list[k];
        live[k + 1] = l;
        const flag_use u = use_of(x);
        l = u.whole || !u.known || x.exception != none ? all : (l & ~u.writes) | u.reads;
    }
    live[0] = l;
}

void maker::untranslated() {
    spill();
    set_rip(pc);
    if (i->exception == invalid_opcode || i->exception == general_protection) {
        li(c, 4, i->exception == invalid_opcode ? 6 : 13);
        li(c, 5, 0);
        bl(c, j.at.trap);
    } else {
        bl(c, j.at.untranslated);
    }
    b(c, j.at.leave);
    ended = true;
}

void maker::count_entry(u64 *counter) {
    constant(c, 3, u64(reinterpret_cast<__UINTPTR_TYPE__>(counter)));
    ld(c, 4, 0, 3);
    addi(c, 4, 4, 1);
    std(c, 4, 0, 3);
}

// For a region that has to find out by itself whether it is still right: `kept` is the word where its bytes are.
void maker::compare_bytes(u32 kept) {
    constant(c, 3, address);
    constant(c, 4, u64(reinterpret_cast<__UINTPTR_TYPE__>(c.base + kept)));
    li(c, 7, 0);
    auto differ = [&] {
        xor_(c, 5, 5, 6);
        or_(c, 7, 7, 5);
    };
    u32 done = 0;
    for (; done + 8 <= span; done += 8) {
        ld(c, 5, done, 3);
        ld(c, 6, done, 4);
        differ();
    }
    if (done && done < span) {                           // the last 8, some of them once more
        li(c, 8, span - 8);
        ldx(c, 5, 3, 8);
        ldx(c, 6, 4, 8);
        differ();
    }
    for (; span < 8 && done < span; done++) {
        lbz(c, 5, done, 3);
        lbz(c, 6, done, 4);
        differ();
    }
    cmpldi(c, 0, 7, 0);
    otherwise(stub::changed, is_eq, false);
}

bool maker::translate(block &k) {
    flags = {};
    forget();
    nstubs = njumps = 0;
    ended = wrong = false;
    pc = address;
    k.whole = !span;
    if (!span)
        span = u32(pcs[count] - address);
    // the bytes, from a multiple of 8 on, for later to be compared with
    k.bytes = 0;
    if (j.guest.guard && (!k.plain || j.opt.halve)) {
        if (c.at % 2)
            emit_word(c, 0);
        k.bytes = c.at;
        for (u32 at = 0; at < span; at += 4) {
            u32 word = 0;
            __builtin_memcpy(&word, bytes + at, span - at < 4 ? span - at : 4);
            emit_word(c, word);
        }
    }
    // the doors
    const u32 before = words_before(c);
    while ((c.at + before) % 8 && !c.full)
        emit_word(c, 0);
    const u32 called_door = c.at + before - 3;
    if (!c.little) {                                     // ELFv1: a function pointer is the address of a descriptor
        const u64 entry = u64(reinterpret_cast<__UINTPTR_TYPE__>(c.base + c.at + 6));
        const u64 descriptor[] = {entry, j.host.toc, 0};
        for (u64 v : descriptor) {
            emit_word(c, u32(v >> 32));
            emit_word(c, u32(v));
        }
    }
    lis(c, 11, called_door * 4 >> 16);
    ori(c, 11, 11, called_door * 4 & 0xFFFF);
    b(c, j.at.enter);
    mflr(c, 0);
    std(c, 0, 16, 1);
    stdu(c, 1, -s64{frame_size}, 1);
    door_word = c.at;
    fault();
    lbz(c, 0, 0, page_register);
    if (j.opt.count)
        count_entry(&k.entries);
    if (k.watch != watched::no)
        compare_bytes(k.bytes);

    for (u32 k = 0; k < count && !ended && !wrong && !c.full; k++) {
        i = &list[k];
        pc = pcs[k];
        next = pcs[k + 1];
        live_flags = live[k + 1];
        live_after = live_flags != 0;
        temporaries = taken = vectors_taken = 0;
        condition_held = false;
        words_at = 0;
        bool done = false;
        if (i->exception == none && use_of(*i).known) {
            switch (i->family) {
            case family_atomics:
                done = atomics();
                break;
            case family_moves:
                done = moves();
                break;
            case family_arithmetic:
                done = i->prefixes & prefix_lock ? atomics() : arithmetic();
                break;
            case family_shifts:
                done = i->prefixes & prefix_lock ? atomics() : shifts();
                break;
            case family_muldiv:
                done = muldiv();
                break;
            case family_strings:
                done = strings();
                break;
            case family_control:
                done = control();
                break;
            case family_sse_int:
            case family_sse3:
            case family_sse4:
            case family_mmx:
                done = vector_instruction();
                break;
            case family_sse_fp:
            case family_sse_cvt:
                done = floating_point();
                break;
            case family_x87:
                done = x87();
                break;
            case family_x87_trans:
                done = by_routine();
                break;
            case family_misc:
                done = misc();
                break;
            }
        }
        if (!done)
            untranslated();
    }
    if (!ended) {
        temporaries = taken = 0;
        condition_held = false;
        leave_region(next);
    }
    write_stubs();
    return !wrong;
}

void maker::run(block &k) {
    address = k.address;
    const u32 at = c.at, faults = j.nfaults, records = j.nrecords;
    for (u32 most = k.plain ? 1 : u32{most_instructions};; most = count > 1 ? count / 2 : 0) {
        if (most) {
            read_code(most, k.watch);
            find_live();
        } else {                                         // cannot be: no single instruction needs so much
            list[0].exception = more_bytes;
        }
        const bool done = translate(k);
        if (c.full || done)
            break;
        c.at = at;
        j.nfaults = faults;
        j.nrecords = records;
    }
    k.code = door_word;
    k.length = span;
}

}  // namespace p18
