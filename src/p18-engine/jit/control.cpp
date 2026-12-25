// The JIT's family `control`: the ways out of a region (jit.h) and the frame of a function.
#include "maker.h"

namespace p18 {

static u64 target(const insn &i, u64 next) {
    const u64 at = next + u64(i.operands[0].value);
    return i.size == 64 ? at : at & ((u64{1} << i.size) - 1);
}

// To an address that is read: it is in r3 then, as the shared code takes it.
static void read_target(maker &m, const operand &o) {
    const source s = m.read(o, first_temporary);
    m.zeros(s.reg, o.size, s.clean, first_temporary);
}

static void call(maker &m, const insn &i) {
    code &c = m.c;
    const bool direct = i.operands[0].kind == relative;
    const u32 bytes = i.size / 8;
    m.spill();
    const u32 to = m.temporary();
    if (direct && target(i, m.next) == m.next) {         // how code asks where it is: no `ret` belongs to it
        constant(c, to, m.next);
        m.push(i.size, to);
        m.jump(m.next, door::inner);
        m.ended = true;
        return;
    }
    if (!direct) {
        read_target(m, i.operands[0]);
        m.temporaries = 1;
    }
    const u32 next = m.temporary();
    constant(c, next, m.next);
    m.guest_store(i.size, next, m.at_register(rsp, -s64(bytes)));
    std(c, rsp, frame_sp, 1);
    std(c, next, frame_next, 1);
    addi(c, rsp, rsp, -s64(bytes));
    if (direct)
        constant(c, to, target(i, m.next));              // for the way without room, and that of a call not linked yet
    ld(c, 0, __builtin_offsetof(state, host_stack_limit), state_register);
    cmpld(c, 0, 1, 0);
    m.otherwise(stub::drop, is_lt, true);
    direct ? m.jump(target(i, m.next), door::called) : bl(c, m.j.at.call_address);
    ld(c, 4, frame_next, 1);
    cmpld(c, 0, 3, 4);
    m.otherwise(stub::elsewhere, is_eq, false);
    m.jump(m.next, door::inner);
    m.ended = true;
}

// loop, loope, loopne and jrcxz
static void by_count(maker &m, const insn &i) {
    code &c = m.c;
    const u64 to = target(i, m.next);
    if (i.op == op_jcxz || i.op == op_jecxz || i.op == op_jrcxz) {
        if (i.address_size == 64)
            cmpdi(c, 0, rcx, 0);
        else
            cmpwi(c, 0, rcx, 0);
        m.branch({is_eq, true}, to);
        return;
    }
    condition also{};
    if (i.op != op_loop) {
        also = m.holds(i.op == op_loope ? 4 : 5);
        m.condition_held = true;
    }
    m.writing(rcx);
    addi(c, rcx, rcx, -1);
    if (i.address_size == 32) {
        clear_above(c, rcx, rcx, 32);
        m.used_as(32, rcx);
    }
    cmpdi(c, 1, rcx, 0);
    if (i.op == op_loop) {
        m.branch({4 + is_eq, false}, to);
        return;
    }
    also.when ? crorc(c, is_lt, 4 + is_eq, also.bit) : cror(c, is_lt, 4 + is_eq, also.bit);
    m.branch({is_lt, false}, to);
}

static void enter(maker &m, const insn &i) {
    code &c = m.c;
    const s64 bytes = i.size / 8, room = i.operands[0].value & 0xFFFF;
    const u32 level = u32(i.operands[1].value) & 31;
    const u32 here = m.temporary(), t = m.temporary(), v = m.temporary();
    // the words of the display lie one below the other, from the frame's address and from the caller's
    auto at = [&](u32 base, s64 distance) {
        li(c, t, distance);
        return place{u8(base), u8(t), false, 0};
    };
    s64 below = bytes;
    m.guest_store(i.size, rbp, at(rsp, -below));
    addi(c, here, rsp, -bytes);
    if (i.size == 16)
        clear_above(c, here, here, 16);
    for (u32 n = 1; n < level; n++) {
        m.guest_load(i.size, v, at(rbp, -bytes * n));
        below += bytes;
        m.guest_store(i.size, v, at(rsp, -below));
    }
    if (level) {
        below += bytes;
        m.guest_store(i.size, here, at(rsp, -below));
    }
    const u32 sp = room ? v : rsp;
    if (room) {                                          // the new top must be there to be written
        m.add_constant(v, rsp, -below - room);
        const u32 again = c.at;
        m.fault();
        lbarx(c, t, 0, v);
        m.fault();
        stbcx_(c, t, 0, v);
        bc(c, is_eq, false, again);
        m.open = open_all;
    }
    m.write_guest(5, i.size, here);
    m.writing(rsp);
    room ? mr(c, rsp, sp) : m.add_constant(rsp, rsp, -below);
}

bool maker::control() {
    if (i->op >= op_jo && i->op <= op_jg) {
        branch(holds(i->op - op_jo), target(*i, next));
        return true;
    }
    switch (i->op) {
    case op_jmp:
        if (i->operands[0].kind == relative) {
            leave_region(target(*i, next));
        } else {
            spill();
            temporary();
            read_target(*this, i->operands[0]);
            b(c, j.at.jump_address);
            ended = true;
        }
        return true;
    case op_call:
        call(*this, *i);
        return true;
    case op_ret:
        spill();
        temporary();
        guest_load(i->size, first_temporary, at_register(rsp, 0));
        writing(rsp);
        add_constant(rsp, rsp, i->size / 8 + (i->count ? i->operands[0].value & 0xFFFF : 0));
        leave_frame();
        ended = true;
        return true;
    case op_loop:
    case op_loope:
    case op_loopne:
    case op_jcxz:
    case op_jecxz:
    case op_jrcxz:
        by_count(*this, *i);
        return true;
    case op_enter:
        enter(*this, *i);
        return true;
    case op_leave: {
        const u32 bytes = i->size / 8;
        const u32 v = temporary();
        guest_load(i->size, v, at_register(rbp, 0));
        writing(rsp);
        addi(c, rsp, rbp, bytes);
        write_guest(5, i->size, v, true);
        return true;
    }
    }
    return false;
}

}  // namespace p18
