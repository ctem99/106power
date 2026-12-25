// The JIT's families `moves` and, of `atomics`, xchg.
#include "maker.h"

namespace p18 {

void maker::exchange() {
    const bool first_is_memory = i->operands[0].kind == memory;
    const operand &at = i->operands[first_is_memory ? 0 : 1], &with = i->operands[first_is_memory ? 1 : 0];
    const u32 size = i->size, bytes = size / 8;
    spill();                                             // r9 to r12 are the stub's to use
    const u32 to = temporary(), address_ = single(address_of(at));
    const u32 number = read_register(with), value = c.little || size == 8 ? number : temporary();
    if (value != number)
        turn(size, value, number);
    u32 back = 0;
    if (bytes > 1) {
        andi_(c, 0, address_, bytes - 1);
        forget_vectors();
        stub &s = otherwise(stub::exchange, is_eq, false);
        s.size = u8(size);
        s.at = u8(address_);
        s.value = u8(number);
        back = nstubs - 1;
    }
    sync(c);
    const u32 again = c.at;
    fault();
    size == 8 ? lbarx(c, to, 0, address_) : size == 16 ? lharx(c, to, 0, address_)
        : size == 32 ? lwarx(c, to, 0, address_) : ldarx(c, to, 0, address_);
    fault();
    size == 8 ? stbcx_(c, value, 0, address_) : size == 16 ? sthcx_(c, value, 0, address_)
        : size == 32 ? stwcx_(c, value, 0, address_) : stdcx_(c, value, 0, address_);
    bc(c, is_eq, false, again);
    sync(c);
    u32 old = to;
    if (!c.little && size > 8) {
        old = value;                                     // which is stored now
        turn(size, old, to);
    }
    if (bytes > 1) {
        stubs[back].to = u8(old);
        stubs[back].back = c.at;
    }
    open = 0;
    write(with, old, true);
}

bool maker::moves() {
    const operand &to = i->operands[0], &from = i->operands[1];
    const u32 size = i->size, target = i->count ? whole_target(to) : 0;
    switch (i->op) {
    case op_mov:
        if (from.kind == immediate) {
            const u64 v = to.size == 64 ? u64(from.value) : u64(from.value) & ((u64{1} << to.size) - 1);
            if (target) {
                writing(target);
                constant(c, target, v);
                used_as(v >> 32 ? 64 : 32, target);
                if (!v)
                    zero_registers |= 1u << target;
            } else {
                const u32 t = temporary();
                constant(c, t, u64(s64(short(v))));      // 8, 16: what is above does not count
                if (to.size > 16)
                    constant(c, t, u64(from.value));
                write(to, t);
            }
            return true;
        }
        [[fallthrough]];
    case op_movzx:
        if (target && from.kind == memory) {
            const place p = address_of(from);
            writing(target);
            guest_load(from.size, target, p);
            used_as(from.size == 64 ? 64 : 32, target);
        } else if (i->op == op_movzx) {
            const u32 r = read_register(from);
            if (target && !from.high) {
                writing(target);
                clear_above(c, target, r, from.size);
                used_as(32, target);
            } else {
                write(to, zeros(r, from.size, from.high), true);
            }
        } else {
            bool is_clean;
            const u32 r = read_register(from, &is_clean);
            const bool zero = to.size >= 32 && zero_registers >> r & 1;
            if (target == r && (size == 64 || is_clean))
                return true;
            write(to, r, is_clean);
            if (target && is_clean)
                used_as(32, target);
            if (target && zero)
                zero_registers |= 1u << target;
        }
        return true;
    case op_movsx:
    case op_movsxd: {
        const source s = read(from);
        if (target && to.size == 64) {
            writing(target);
            signs(s.reg, from.size, target);
        } else if (from.size >= to.size) {
            write(to, s.reg, s.clean);
        } else {
            write(to, signs(s.reg, from.size));
        }
        return true;
    }
    case op_lea:
        if (target) {
            writing(target);
            sum(from, target);
            if (to.size == 32 && i->address_size != 32)
                clear_above(c, target, target, 32);
            used_as(i->address_size == 32 ? 32 : to.size, target);
        } else {
            write(to, sum(from, 0));
        }
        return true;
    case op_xchg:
        if (to.kind == memory || from.kind == memory) {
            exchange();
        } else {
            const u32 a = zeros(host_of(to.reg), 64, true, temporary()), b_ = temporary();
            to.high ? srdi(c, a, a, 8) : void();
            from.high ? srdi(c, b_, host_of(from.reg), 8) : mr(c, b_, host_of(from.reg));
            write(to, b_);
            write(from, a);
        }
        return true;
    case op_bswap:
        if (to.size == 16) {
            const u32 t = temporary();
            li(c, t, 0);
            write(to, t);
        } else {
            const u32 t = temporary();
            swap(to.size, t, host_of(to.reg));
            write(to, t, true);
        }
        return true;
    case op_push: {
        const u32 r = read_register(to);
        push(size, r);
        return true;
    }
    case op_pop: {
        const u32 bytes = size / 8;
        if (target && target != rsp) {
            const place p = at_register(rsp, 0);
            writing(target);
            guest_load(size, target, p);
            used_as(size, target);
            writing(rsp);
            addi(c, rsp, rsp, bytes);
            return true;
        }
        const u32 t = temporary();
        guest_load(size, t, at_register(rsp, 0));
        if (to.kind == memory)
            guest_store(size, t, address_of(to, to.reg == 4 ? bytes : 0));
        writing(rsp);
        addi(c, rsp, rsp, bytes);
        if (to.kind != memory)
            write(to, t, true);
        return true;
    }
    case op_cbw:
        write_guest(0, 16, signs(rax, 8));
        return true;
    case op_cwde:
        write_guest(0, 32, signs(rax, 16));
        return true;
    case op_cdqe:
        writing(rax);
        extsw(c, rax, rax);
        return true;
    case op_cwd: {
        const u32 t = signs(rax, 16);
        srawi(c, t, t, 31);
        write_guest(2, 16, t);
        extended = 16;
        return true;
    }
    case op_cdq:
        writing(rdx);
        srawi(c, rdx, rax, 31);
        clear_above(c, rdx, rdx, 32);
        used_as(32, rdx);
        extended = 32;
        return true;
    case op_cqo:
        writing(rdx);
        sradi(c, rdx, rax, 63);
        extended = 64;
        return true;
    }
    if (i->op >= op_cmovo && i->op <= op_cmovg) {
        const condition is = holds(i->op - op_cmovo);
        condition_held = true;
        const u32 before = temporaries;
        bool is_clean;
        const u32 r = read_register(from, &is_clean), old = host_of(to.reg);
        const bool both = is_clean && clean(old, 32);
        writing(old);
        const u32 t = to.size == 64 || (to.size == 32 && both) ? old : temporary();
        isel(c, t, is.when ? r : old, is.when ? old : r, is.bit);
        if (t != old)
            to.size == 32 ? clear_above(c, old, t, 32) : rldimi(c, old, t, 0, 48);
        used_as(to.size, old);
        temporaries = before;
        return true;
    }
    if (i->op >= op_seto && i->op <= op_setg) {
        const condition is = holds(i->op - op_seto);
        condition_held = true;
        const u32 one = temporary();
        li(c, one, 1);
        if (is.when) {
            const u32 t = temporary();
            li(c, t, 0);
            isel(c, t, one, t, is.bit);
            write(to, t, true);
        } else {
            isel(c, one, 0, one, is.bit);
            write(to, one, true);
        }
        return true;
    }
    return false;
}

}  // namespace p18
