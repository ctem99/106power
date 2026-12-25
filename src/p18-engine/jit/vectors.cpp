// The integer instructions on XMM and MMX registers, of the families sse_int, sse3, sse4 and mmx: moves, logic, shuffles,
// arithmetic. Page numbers are those of the PDF of Intel's combined manual, 325462; "ISA" is the Power ISA 2.07B. How the lanes
// lie, and why the operations are done as they are: lift/sse_int.cpp and its neighbours, which make the same results.
//
// An XMM register is in the state block, always: every write goes there at once. v4 to v19 hold copies of xmm0 to xmm15, so
// that a region loads each of them once. So a fault finds the registers in the block, a routine of the runtime needs no
// more than to forget the copies, and a region is entered and left without a word for them. v0 to v3 are for the
// instruction, and the copies it does not use when that is not enough.
#include "../routines/x87.h"
#include "maker.h"

namespace p18 {

enum : u32 { first_copy = 4, turner = 3, general_protection_fault = 13, floating_point_error = 16 };
constexpr u64 at_xmm = __builtin_offsetof(state, xmm), at_x87 = __builtin_offsetof(state, x87);

u32 maker::vector() {
    for (u32 v = 0; v <= turner; v++)
        if (!(vectors_taken >> v & 1)) {
            vectors_taken |= 1u << v;
            if (v == turner)
                turner_known = false;
            return v;
        }
    for (u32 n = 16; n--;)
        if (!(vectors_taken >> (first_copy + n) & 1)) {
            vectors_taken |= 1u << (first_copy + n);
            copies &= ~(1u << n);
            return first_copy + n;
        }
    wrong = true;
    return 0;
}

void maker::forget_vectors() {
    copies = 0;
    turner_known = one_known[0] = one_known[1] = false;
}

void maker::forget() {
    forget_vectors();
    calm = in_mmx = usual = false;
    for (u8 &f : fine)
        f = 0;
    short_registers = zero_registers = extended = 0;
    open = open_all;
}

u32 maker::xmm(u32 n) {
    const u32 v = first_copy + n;
    vectors_taken |= 1u << v;
    if (!(copies >> n & 1)) {
        li(c, 0, s64(at_xmm + 16 * n));
        lxvd2x(c, v, state_register, 0);
        copies |= 1u << n;
    }
    return v;
}

void maker::set_xmm(u32 n, u32 v) {
    const u32 to = first_copy + n;
    if (to != v)
        xxlor(c, to, v, v);
    li(c, 0, s64(at_xmm + 16 * n));
    stxvd2x(c, to, state_register, 0);
    copies |= 1u << n;
    fine[n] = 0;
}

// lvsl gives the bytes 0 to 15 at an address that is a multiple of 16, as the state block's is; byte n ^ 7 is what turns
// the bytes of each half round.
u32 maker::byte_turner() {
    if (!turner_known) {
        wrong |= vectors_taken >> turner & 1;            // the instruction has the register for something else
        vectors_taken |= 1u << turner;
        const u32 v = vector();
        lvsl(c, turner, 0, state_register);
        vspltisb(c, v, 7);
        xxlxor(c, turner, turner, v);
        turner_known = true;
    }
    vectors_taken |= 1u << turner;
    return turner;
}

void maker::guest_load_vector(u32 v, u32 at) {
    const u32 t = c.little ? 0 : byte_turner();
    order_access(false);
    fault();
    lxvd2x(c, v, 0, at);
    if (!c.little)
        vperm(c, v, v, v, t);
}

void maker::guest_store_vector(u32 v, u32 at) {
    if (!c.little) {
        const u32 t = byte_turner(), turned = vector();
        vperm(c, turned, v, v, t);
        v = turned;
    }
    order_access(true);
    fault();
    stxvd2x(c, v, 0, at);
}

u32 maker::aligned(const operand &o) {                   // "must be aligned on a 16-byte boundary", p. 260 and 276; #GP, p. 3395
    const u32 at = single(address_of(o));
    andi_(c, 0, at, 15);
    trap_if(is_eq, false, general_protection_fault);
    return at;
}

void maker::load_literal(u32 v, u64 left, u64 right) {
    const u64 both[] = {left, right};
    constant(c, 0, literal(c, both, 2));
    lxvd2x(c, v, 0, 0);
}

namespace {

using form = void (*)(code &, u32, u32, u32);

// Operations of one POWER8 instruction, the destination on the left.
form single_form(u32 op) {
    switch (op) {
    case op_andps: case op_andpd: case op_pand: return xxland;
    case op_orps: case op_orpd: case op_por: return xxlor;
    case op_xorps: case op_xorpd: case op_pxor: return xxlxor;
    case op_paddb: return vaddubm;
    case op_paddw: return vadduhm;
    case op_paddd: return vadduwm;
    case op_paddq: return vaddudm;
    case op_psubb: return vsububm;
    case op_psubw: return vsubuhm;
    case op_psubd: return vsubuwm;
    case op_psubq: return vsubudm;
    case op_paddsb: return vaddsbs;
    case op_paddsw: return vaddshs;
    case op_paddusb: return vaddubs;
    case op_paddusw: return vadduhs;
    case op_psubsb: return vsubsbs;
    case op_psubsw: return vsubshs;
    case op_psubusb: return vsububs;
    case op_psubusw: return vsubuhs;
    case op_pminub: return vminub;
    case op_pminuw: return vminuh;
    case op_pminud: return vminuw;
    case op_pminsb: return vminsb;
    case op_pminsw: return vminsh;
    case op_pminsd: return vminsw;
    case op_pmaxub: return vmaxub;
    case op_pmaxuw: return vmaxuh;
    case op_pmaxud: return vmaxuw;
    case op_pmaxsb: return vmaxsb;
    case op_pmaxsw: return vmaxsh;
    case op_pmaxsd: return vmaxsw;
    case op_pavgb: return vavgub;
    case op_pavgw: return vavguh;
    case op_pcmpeqb: return vcmpequb;
    case op_pcmpeqw: return vcmpequh;
    case op_pcmpeqd: return vcmpequw;
    case op_pcmpeqq: return vcmpequd;
    case op_pcmpgtb: return vcmpgtsb;
    case op_pcmpgtw: return vcmpgtsh;
    case op_pcmpgtd: return vcmpgtsw;
    case op_pcmpgtq: return vcmpgtsd;
    case op_pmuludq: return vmulouw;
    case op_pmuldq: return vmulosw;
    case op_pmulld: return vmuluwm;
    default: return nullptr;
    }
}

struct vectors {
    maker &m;
    code &c;
    const insn &i;
    const operand &to, &from;
    const bool mmx;                                      // the operands are 64 bits, in the left halves
    const u32 k;                                         // the constant

    explicit vectors(maker &m)
        : m(m), c(m.c), i(*m.i), to(i.operands[0]), from(i.operands[1]), mmx(to.kind == mmx_register || from.kind == mmx_register),
          k(i.count ? u32(i.operands[i.count - 1].value) & 0xFF : 0) {}

    // ---- operands

    u32 left(u32 general) const {                        // a vector register with that number on the left
        const u32 v = m.vector();
        mtvsrd(c, v, general);
        return v;
    }
    u32 general(u32 v, u32 half) const {                 // a half in a general register
        const u32 r = m.temporary();
        if (half) {
            const u32 t = m.vector();
            xxpermdi(c, t, v, v, 2);
            v = t;
        }
        mfvsrd(c, r, v);
        return r;
    }
    u32 number() const {                                 // a source of 64 bits or less, with zeros above
        bool clean = false;
        const u32 r = m.read_register(from, &clean);
        return m.zeros(r, from.size, clean);
    }
    u32 a() const {                                      // the destination as it was, in a register that may be written
        if (!mmx)
            return m.xmm(to.reg);
        const u32 v = m.vector();
        li(c, 0, s64(at_x87 + sizeof(x87_value) * to.reg));
        lxsdx(c, v, state_register, 0);
        return v;
    }
    u32 b(bool any_address = false) const {
        const u32 v = from.kind == xmm_register ? m.xmm(from.reg) : m.vector();
        if (from.kind == mmx_register) {
            li(c, 0, s64(at_x87 + sizeof(x87_value) * from.reg));
            lxsdx(c, v, state_register, 0);
        } else if (from.kind == memory && from.size == 128) {
            m.guest_load_vector(v, any_address ? m.single(m.address_of(from)) : m.aligned(from));
        } else if (from.kind != xmm_register) {
            mtvsrd(c, v, number());
        }
        return v;
    }
    u32 target() const {                                 // where the result is made: not a register of a source it still needs
        if (mmx || (from.kind == xmm_register && to.reg == from.reg))
            return m.vector();
        m.vectors_taken |= 1u << (first_copy + to.reg);
        m.copies &= ~(1u << to.reg);
        return first_copy + to.reg;
    }
    bool set(u32 v) const {
        if (!mmx) {
            m.vectors_taken |= 1u << (first_copy + to.reg);
            m.set_xmm(to.reg, v);
            return true;
        }
        li(c, 0, s64(at_x87 + sizeof(x87_value) * to.reg));
        stxsdx(c, v, state_register, 0);
        return filled();
    }
    bool filled() const {                                // the bits above a written MMX register, p. 3660
        li(c, 0, 0);
        ori(c, 0, 0, 0xFFFF);
        std(c, 0, s64(at_x87 + sizeof(x87_value) * to.reg + __builtin_offsetof(x87_value, sign_exponent)), state_register);
        return true;
    }
    u32 zero() const {
        const u32 v = m.vector();
        xxlxor(c, v, v, v);
        return v;
    }

    // ---- orders

    void change_words(u32 v, u32 from_) const {          // the two words of each half change places
        const u32 t = m.vector();
        xxsldwi(c, t, from_, from_, 1);
        vmrgew(c, v, t, from_);
    }
    void change_halves(u32 v) const { xxpermdi(c, v, v, v, 2); }
    // Bytes in x86's order, those of `x` being 0 to 15 and those of `y` 16 to 31.
    template <class F> void permute(u32 v, u32 x, u32 y, F byte) const {
        u64 halves[2] = {};
        for (u32 n = 0; n < 16; n++)
            halves[n / 8] |= u64{(byte(n) & 31) ^ 7} << 8 * (n % 8);
        const u32 t = m.vector();
        m.load_literal(t, halves[0], halves[1]);
        vperm(c, v, x, y, t);
    }
    void words(u32 v, u32 x, u32 y, u32 l0, u32 l1, u32 l2, u32 l3) const {
        const u32 lanes[] = {l0, l1, l2, l3};
        permute(v, x, y, [&](u32 n) { return 4 * lanes[n / 4] + n % 4; });
    }

    bool shuffled_words(u32 v, u32 x) const {            // of one register, the lanes in `k`
        const u32 l0 = k & 3, l1 = k >> 2 & 3;
        if (k == 0x55 * l0)
            xxspltw(c, v, x, l0 ^ 1);
        else if (k == 0xE4)
            xxlor(c, v, x, x);
        else if (k == 0x4E || k == 0x44 || k == 0xEE)
            xxpermdi(c, v, x, x, k == 0x4E ? 2 : k == 0x44 ? 0 : 3);
        else if (k == 0xB1)
            change_words(v, x);
        else if (k == 0xA0)
            vmrgow(c, v, x, x);
        else if (k == 0xF5)
            vmrgew(c, v, x, x);
        else
            words(v, x, x, l0, l1, k >> 4 & 3, k >> 6);
        return set(v);
    }
    bool shufps() const {
        const u32 y = b(), x = a(), v = target();
        if (to.reg == from.reg && from.kind != memory)
            return shuffled_words(v, x);
        if (k == 0x44 || k == 0xEE || k == 0xE4 || k == 0x4E)
            xxpermdi(c, v, x, y, k == 0x44 ? 0 : k == 0xEE ? 3 : k == 0xE4 ? 1 : 2);
        else
            words(v, x, y, k & 3, k >> 2 & 3, 4 + (k >> 4 & 3), 4 + (k >> 6));
        return set(v);
    }
    bool halves(u32 which) const {                       // of the destination, then of the source, as xxpermdi has them
        const u32 y = b(), x = a(), v = target();
        xxpermdi(c, v, x, y, which);
        return set(v);
    }
    bool halves_of_source(u32 which) const {
        const u32 y = b(), v = target();
        xxpermdi(c, v, y, y, which);
        return set(v);
    }
    bool four_words(u32 first) const {                   // pshuflw, pshufhw; pshufw
        const u32 y = b(), v = target();
        permute(v, y, y, [&](u32 n) { return n / 8 == first / 4 ? 2 * (first + (k >> 2 * (n / 2 % 4) & 3)) + n % 2 : n; });
        return set(v);
    }
    // The host's merge has the lanes from the left, x86's order within a half; so the halves are the other way round. Of MMX
    // registers one merge has both results.
    bool unpack(form merge, bool other_half) const {
        const u32 y = b(), x = a(), v = target();
        merge(c, v, y, x);
        if (other_half)
            change_halves(v);
        return set(v);
    }
    bool pack(form f) const {
        const u32 y = b(), x = a(), v = target();
        if (mmx) {
            xxpermdi(c, v, y, x, 0);
            f(c, v, v, v);
        } else {
            f(c, v, x, y);
            change_words(v, v);
        }
        return set(v);
    }
    // Shifts by whole bytes: with the halves changed a register is one number of 128 bits, and vsldoi takes its bytes from two.
    // `x` above `y`, shifted right.
    bool bytes_of(u32 v, u32 x, u32 y, u32 n) const {
        if (n == 8) {
            xxpermdi(c, v, y, x, 2);
            return set(v);
        }
        const u32 t = m.vector();
        xxpermdi(c, t, x, x, 2);
        u32 s = t;
        if (x != y) {
            s = m.vector();
            xxpermdi(c, s, y, y, 2);
        }
        n ? vsldoi(c, v, t, s, 16 - n) : xxlor(c, v, s, s);
        change_halves(v);
        return set(v);
    }
    bool shift_bytes(bool is_left) const {               // more than 15 clears all, p. 1754
        const u32 v = first_copy + to.reg;
        if (k > 15) {
            xxlxor(c, v, v, v);
            return set(v);
        }
        const u32 x = a();
        if (!k)
            return true;
        const u32 z = zero();
        return is_left ? bytes_of(v, x, z, 16 - k) : bytes_of(v, z, x, k);
    }
    bool aligned_bytes() const {                         // palignr: the destination above the source, shifted right, p. 1505
        const u32 y = b(), n = mmx ? (k < 16 ? k : 16) : k < 32 ? k : 32;
        const u32 x = a(), v = target();
        if (mmx) {
            if (n < 8) {
                xxpermdi(c, v, x, y, 0);
                if (n)
                    vsldoi(c, v, v, v, 8 - n);
                else
                    change_halves(v);
            } else {
                const u32 z = zero();
                xxpermdi(c, v, z, x, 0);
                n < 16 ? vsldoi(c, v, v, v, 16 - n) : xxlor(c, v, z, z);
            }
            return set(v);
        }
        if (n < 16)
            return bytes_of(v, x, y, n);
        const u32 z = zero();
        if (n < 32)
            return bytes_of(v, z, x, n - 16);
        return set(z);
    }
    // pshufb: the lowest bits of a byte of the mask name a byte of the destination, bit 7 clears, p. 1711
    bool chosen_bytes() const {
        const u32 y = b();
        u32 x = a();
        const u32 v = m.vector(), seven = m.vector(), names = m.vector();
        if (mmx)
            xxpermdi(c, x, x, x, 0);
        vspltisb(c, seven, 7);
        xxlxor(c, names, y, seven);
        vperm(c, v, x, x, names);
        vsrab(c, seven, y, seven);
        xxlandc(c, v, v, seven);
        return set(v);
    }

    // ---- numbers between the registers

    bool load(u32 r) const {                             // the rest is 0
        const u32 v = left(r), z = zero();
        xxpermdi(c, v, v, z, 0);
        return set(v);
    }
    bool store(u32 v, u32 half) const {
        m.write(to, general(v, half));
        return true;
    }
    bool one_lane() const {                              // movd, movq; movss and movsd with memory, p. 1343
        if (mmx) {
            if (to.kind == mmx_register && from.kind != mmx_register) {
                const u32 r = number();
                std(c, r, s64(at_x87 + sizeof(x87_value) * to.reg), state_register);
                return filled();
            }
            const u32 r = m.temporary();
            ld(c, r, s64(at_x87 + sizeof(x87_value) * from.reg), state_register);
            if (to.kind == mmx_register) {
                std(c, r, s64(at_x87 + sizeof(x87_value) * to.reg), state_register);
                return filled();
            }
            m.write(to, r);
            return true;
        }
        if (to.kind != xmm_register)
            return store(m.xmm(from.reg), 0);
        if (from.kind != xmm_register)
            return load(number());
        const u32 y = m.xmm(from.reg), v = target(), z = zero();
        xxpermdi(c, v, y, z, 0);
        return set(v);
    }
    bool scalar(u32 bits) const {                        // between two registers the upper lanes stay, p. 1393, 1406
        if (to.kind == memory || from.kind == memory)
            return one_lane();
        const u32 y = m.xmm(from.reg), x = m.xmm(to.reg), v = first_copy + to.reg;
        if (bits == 64) {
            xxpermdi(c, v, y, x, 1);
            return set(v);
        }
        const u32 t = m.vector();
        xxsldwi(c, t, y, y, 1);
        vmrgew(c, t, x, t);
        xxpermdi(c, v, t, x, 1);
        return set(v);
    }
    bool one_half(u32 half) const {                      // movlps, movhps and their like: the other half stays
        if (to.kind == memory)
            return store(m.xmm(from.reg), half);
        const u32 y = left(number()), x = a();
        half ? xxpermdi(c, x, x, y, 0) : xxpermdi(c, x, y, x, 1);
        return set(x);
    }
    bool move(bool tested) const {
        if (to.kind == memory) {
            const u32 v = m.xmm(from.reg);
            m.guest_store_vector(v, tested ? m.aligned(to) : m.single(m.address_of(to)));
            return true;
        }
        if (from.kind == xmm_register) {
            const u8 fine = m.fine[from.reg];
            set(m.xmm(from.reg));
            m.fine[to.reg] = fine;
            return true;
        }
        const u32 v = first_copy + to.reg;
        m.copies &= ~(1u << to.reg);
        m.vectors_taken |= 1u << v;
        m.guest_load_vector(v, tested ? m.aligned(from) : m.single(m.address_of(from)));
        return set(v);
    }
    bool extract(u32 bits) const {                       // to a register "zero-extended", p. 1572
        const u32 lane = k & (mmx ? 63 : 127) / bits;
        const u32 shift = lane * bits % 64;
        u32 r;
        if (mmx) {
            r = m.temporary();
            ld(c, r, s64(at_x87 + sizeof(x87_value) * from.reg), state_register);
        } else {
            r = general(m.xmm(from.reg), lane * bits / 64);
        }
        if (bits < 64)
            rldicl(c, r, r, (64 - shift) & 63, 64 - bits);
        m.write(to, r, bits <= 32);
        return true;
    }
    bool insert_lane(u32 value, u32 bits, u32 lane) const {
        const u32 shift = lane * bits % 64, half = lane * bits / 64;
        const u32 x = a();
        if (bits < 64) {
            const u32 r = general(x, half);
            rldimi(c, r, value, shift, 64 - shift - bits);
            value = r;
        }
        const u32 y = left(value);
        half ? xxpermdi(c, x, x, y, 0) : xxpermdi(c, x, y, x, 1);
        return set(x);
    }
    bool insert(u32 bits) const { return insert_lane(m.read_register(from), bits, k & (mmx ? 63 : 127) / bits); }
    bool insertps() const {                              // the lane of a source in memory is the only one, p. 1168
        u32 r;
        if (from.kind == memory) {
            r = m.read_register(from);
        } else {
            r = general(m.xmm(from.reg), k >> 7);
            if (k >> 6 & 1)
                srdi(c, r, r, 32);
        }
        insert_lane(r, 32, k >> 4 & 3);
        if (k & 15) {
            const u32 v = first_copy + to.reg, t = m.vector();
            u64 keep[2] = {};
            for (u32 n = 0; n < 4; n++)
                if (!(k >> n & 1))
                    keep[n / 2] |= u64{0xFFFFFFFF} << 32 * (n % 2);
            m.load_literal(t, keep[0], keep[1]);
            xxland(c, v, v, t);
            return set(v);
        }
        return true;
    }
    // The top bits of the lanes as a number, lane 0's the lowest. vbpermq puts the bit that byte k of its mask names, counted
    // from the left, at bit 15 - k of the left half, and 0 for a name above 127 (ISA p. 344).
    bool sign_mask(u32 bits) const {
        u64 names[2] = {0x8080808080808080, 0x8080808080808080};
        for (u32 n = 0; n < (mmx ? 64 : 128) / bits; n++) {
            u64 &half = names[n < 8];
            half = (half & ~(u64{0xFF} << 8 * (n % 8))) | u64{(((n + 1) * bits / 8 - 1) ^ 7) * 8} << 8 * (n % 8);
        }
        const u32 y = b(), t = m.vector();
        m.load_literal(t, names[0], names[1]);
        vbpermq(c, t, y, t);
        m.write(to, general(t, 0), true);
        return true;
    }

    // ---- arithmetic

    bool simple(form f) const {
        // of a register with itself some give the same whatever is in it
        if (!mmx && from.kind == xmm_register && to.reg == from.reg &&
            (f == xxlxor || f == vsububm || f == vsubuhm || f == vsubuwm || f == vsubudm || f == vcmpequb || f == vcmpequh || f == vcmpequw)) {
            const u32 v = first_copy + to.reg;
            f(c, v, v, v);
            return set(v);
        }
        const u32 y = b(), x = a();
        f(c, x, x, y);
        return set(x);
    }
    bool and_not() const {
        const u32 y = b(), x = a();
        xxlandc(c, x, y, x);
        return set(x);
    }
    bool with_zero(void (*f)(code &, u32, u32, u32, u32)) const {
        const u32 y = b(), x = a(), z = zero();
        f(c, x, x, y, z);
        return set(x);
    }
    bool high_product(form even, form odd) const {       // the upper halves of the eight products
        const u32 y = b(), x = a(), e = m.vector(), n = m.vector();
        even(c, e, x, y);
        odd(c, x, x, y);
        vspltisw(c, n, -16);
        vsrw(c, x, x, n);
        vsrw(c, e, e, n);
        vslw(c, e, e, n);
        xxlor(c, x, x, e);
        return set(x);
    }
    bool rounded_products() const {                      // pmulhrsw, as in lift/sse3.cpp
        const u32 y = b(), x = a(), n = m.vector();
        vspltish(c, n, -1);
        vmhraddshs(c, x, x, y, n);
        vsubuhm(c, x, x, n);
        return set(x);
    }
    bool byte_products() const {                         // pmaddubsw: unsigned bytes by signed ones, p. 1600
        const u32 y = b(), x = a(), eight = m.vector(), z = m.vector(), low = m.vector(), t = m.vector();
        vspltish(c, eight, 8);
        xxlxor(c, z, z, z);
        vslh(c, low, x, eight);
        vsrh(c, low, low, eight);
        vslh(c, t, y, eight);
        vsrah(c, t, t, eight);
        vmladduhm(c, low, low, t, z);
        vsrah(c, t, y, eight);
        vsrh(c, x, x, eight);
        vmladduhm(c, x, x, t, z);
        vaddshs(c, x, x, low);
        return set(x);
    }
    bool differences() const {                           // psadbw: the sum of eight in each half, p. 1707
        const u32 y = b(), x = a(), t = m.vector(), z = m.vector();
        vmaxub(c, t, x, y);
        vminub(c, x, x, y);
        vsububm(c, x, t, x);
        xxlxor(c, z, z, z);
        vsum4ubs(c, x, x, z);
        vsum2sws(c, x, x, z);
        return set(x);
    }
    bool magnitude(form subtract, form most) const {     // of the least number the same bits
        const u32 y = b(), t = zero(), v = target();
        subtract(c, t, t, y);
        most(c, v, t, y);
        return set(v);
    }
    bool signs(form greater, form subtract, form equal) const {        // psign: negated, cleared or kept, p. 1726
        const u32 y = b(), x = a(), z = zero(), less = m.vector(), v = m.vector();
        greater(c, less, z, y);
        equal(c, z, y, z);
        xxlxor(c, v, x, less);
        subtract(c, v, v, less);
        xxlandc(c, v, v, z);
        return set(v);
    }
    // Each two neighbours, the destination's first. The packs take every second lane.
    bool horizontal(u32 bits, form f) const {
        const form every_second = bits == 16 ? vpkuwum : vpkudum;
        const u32 y = b(), x = a(), even = m.vector(), odd = m.vector();
        u32 s = x, t = y;
        if (mmx) {
            xxpermdi(c, x, y, x, 0);
            t = x;
        }
        every_second(c, even, s, t);
        vsldoi(c, odd, s, s, 16 - bits / 8);
        u32 second = odd;
        if (s != t) {
            second = m.vector();
            vsldoi(c, second, t, t, 16 - bits / 8);
        }
        every_second(c, odd, odd, second);
        f(c, even, even, odd);
        if (!mmx)
            change_words(even, even);
        return set(even);
    }
    // Shifts of lanes. The count is all 64 bits of the source's low half; a large one clears the lanes, or fills them with
    // the sign, p. 1732, 1744, 1756.
    bool shift(u32 bits, form f, bool sign) const {
        if (from.kind == immediate) {
            if (k >= bits && !sign)
                return set(zero());
            const u32 x = a(), n = k < bits ? k : bits - 1, t = m.vector();
            if (n < 16)
                bits == 16 ? vspltish(c, t, n) : vspltisw(c, t, n);
            else if (bits == 32 || n >= 48)
                vspltisw(c, t, s64{n} - bits);
            else {
                li(c, 0, n);
                mtvsrd(c, t, 0);
                xxpermdi(c, t, t, t, 0);
            }
            f(c, x, x, t);
            return set(x);
        }
        const u32 y = b(), x = a(), small = m.vector(), t = m.vector();
        vspltisb(c, t, bits == 16 ? 4 : bits == 32 ? 5 : 6);
        xxpermdi(c, small, y, y, 0);
        vsrd(c, small, small, t);
        xxlxor(c, t, t, t);
        vcmpequd(c, small, small, t);
        bits == 16 ? vsplth(c, t, y, 3) : bits == 32 ? vspltw(c, t, y, 1) : xxpermdi(c, t, y, y, 0);
        if (sign) {
            xxlorc(c, t, t, small);
            f(c, x, x, t);
        } else {
            f(c, x, x, t);
            xxland(c, x, x, small);
        }
        return set(x);
    }

    // ---- SSE4.1

    bool chosen(u32 bits) const {                        // pblendvb and its like: by the top bits of XMM0's lanes
        const u32 y = b(), x = a(), mask = m.xmm(0), t = zero();
        bits == 8 ? vcmpgtsb(c, t, t, mask) : bits == 32 ? vcmpgtsw(c, t, t, mask) : vcmpgtsd(c, t, t, mask);
        const u32 v = first_copy + to.reg;
        xxsel(c, v, x, y, t);
        return set(v);
    }
    bool blend(u32 bits) const {
        const u32 y = b(), x = a();
        if (bits == 64) {
            const u32 which = k & 3;
            if (which == 3)
                return set(y);
            if (which == 1)
                xxpermdi(c, x, y, x, 1);
            if (which == 2)
                xxpermdi(c, x, x, y, 1);
            return set(x);
        }
        u64 mask[2] = {};
        for (u32 n = 0; n < 128 / bits; n++)
            if (k >> n & 1)
                mask[n * bits / 64] |= ((u64{1} << bits) - 1) << n * bits % 64;
        const u32 t = m.vector();
        m.load_literal(t, mask[0], mask[1]);
        xxsel(c, x, x, y, t);
        return set(x);
    }
    // pmovsx, pmovzx: the low lanes of the source, from memory no more bytes than are used and at any address
    bool extended(u32 narrow, u32 bits, bool sign) const {
        const u32 y = b(), v = target(), z = sign ? 0 : zero();
        u32 x = y;
        for (u32 n = narrow; n < bits; n *= 2) {
            if (sign)
                n == 8 ? vupkhsb(c, v, x) : n == 16 ? vupkhsh(c, v, x) : vupkhsw(c, v, x);
            else
                n == 8 ? vmrghb(c, v, z, x) : n == 16 ? vmrghh(c, v, z, x) : vmrghw(c, v, z, x);
            change_halves(v);
            x = v;
        }
        return set(v);
    }
    // ptest: ZF when source and destination have no bit in common, CF when the source has none the destination lacks; the
    // others are 0, p. 1788
    bool test() const {
        const u32 y = b(), x = a(), t = m.vector();
        auto none = [&] {                                // 1 when `t` is 0
            const u32 r = general(t, 0), high = general(t, 1);
            or_(c, r, r, high);
            m.temporaries--;
            cntlzd(c, r, r);
            srdi(c, r, r, 6);
            return r;
        };
        xxland(c, t, y, x);
        const u32 zf_ = none();
        xxlandc(c, t, y, x);
        const u32 cf_ = none();
        m.replace();
        const u32 word = m.slot();
        rldimi(c, cf_, zf_, at_zf, 63 - at_zf);
        mr(c, word, cf_);
        m.set_word(word);
        return true;
    }

    bool make() const;
};

}  // namespace

// Those a routine does.
bool left_to_routine(u32 op) {
    switch (op) {
    case op_maskmovq: case op_maskmovdqu:
    case op_cvtpi2ps: case op_cvtpi2pd: case op_cvtps2pi: case op_cvttps2pi: case op_cvtpd2pi: case op_cvttpd2pi:
    case op_phminposuw: case op_mpsadbw: case op_dpps: case op_dppd: case op_crc32:
    case op_roundps: case op_roundpd: case op_roundss: case op_roundsd:
    case op_pcmpestrm: case op_pcmpestri: case op_pcmpistrm: case op_pcmpistri:
        return true;
    }
    return false;
}

namespace {

bool vectors::make() const {
    if (const form f = single_form(i.op))
        return simple(f);
    switch (i.op) {
    case op_movaps: case op_movapd: case op_movdqa: case op_movntdqa:
    case op_movntps: case op_movntpd: case op_movntdq:   // the hint not to keep the line in the cache is dropped
        return move(true);
    case op_movups: case op_movupd: case op_movdqu: case op_lddqu:
        return move(false);
    case op_movnti:
        m.write(to, m.read_register(from));
        return true;
    case op_movss: return scalar(32);
    case op_movsd: return scalar(64);
    case op_movd: case op_movq: case op_movntq: return one_lane();
    case op_movdq2q: case op_movq2dq: {
        const u32 r = m.temporary();
        if (from.kind == mmx_register) {
            ld(c, r, s64(at_x87 + sizeof(x87_value) * from.reg), state_register);
            const u32 v = left(r), z = zero();
            xxpermdi(c, v, v, z, 0);
            m.vectors_taken |= 1u << (first_copy + to.reg);
            m.set_xmm(to.reg, v);
            return true;
        }
        mfvsrd(c, r, m.xmm(from.reg));
        std(c, r, s64(at_x87 + sizeof(x87_value) * to.reg), state_register);
        return filled();
    }
    case op_movlps: case op_movlpd: return one_half(0);
    case op_movhps: case op_movhpd: return one_half(1);
    case op_movhlps: {
        const u32 y = b(), x = a();
        xxpermdi(c, x, y, x, 3);
        return set(x);
    }
    case op_movlhps: case op_punpcklqdq: case op_unpcklpd: return halves(0);
    case op_punpckhqdq: case op_unpckhpd: return halves(3);
    case op_shufpd: return halves((k & 1) << 1 | (k >> 1 & 1));
    case op_shufps: return shufps();
    case op_pshufd: {
        const u32 y = b();
        return shuffled_words(target(), y);
    }
    case op_pshuflw: case op_pshufw: return four_words(0);
    case op_pshufhw: return four_words(4);
    case op_movddup: return halves_of_source(0);
    case op_movsldup: case op_movshdup: {
        const u32 y = b(), v = target();
        i.op == op_movsldup ? vmrgow(c, v, y, y) : vmrgew(c, v, y, y);
        return set(v);
    }
    case op_movmskps: return sign_mask(32);
    case op_movmskpd: return sign_mask(64);
    case op_pmovmskb: return sign_mask(8);
    case op_pinsrb: return insert(8);
    case op_pinsrw: return insert(16);
    case op_pinsrd: return insert(32);
    case op_pinsrq: return insert(64);
    case op_insertps: return insertps();
    case op_pextrb: return extract(8);
    case op_pextrw: return extract(16);
    case op_pextrd: case op_extractps: return extract(32);
    case op_pextrq: return extract(64);

    case op_andnps: case op_andnpd: case op_pandn: return and_not();
    case op_punpcklbw: return unpack(vmrghb, true);
    case op_punpcklwd: return unpack(vmrghh, true);
    case op_punpckldq: case op_unpcklps: return unpack(vmrghw, true);
    case op_punpckhbw: return unpack(mmx ? vmrghb : vmrglb, !mmx);
    case op_punpckhwd: return unpack(mmx ? vmrghh : vmrglh, !mmx);
    case op_punpckhdq: case op_unpckhps: return unpack(mmx ? vmrghw : vmrglw, !mmx);
    case op_packsswb: return pack(vpkshss);
    case op_packuswb: return pack(vpkshus);
    case op_packssdw: return pack(vpkswss);
    case op_packusdw: return pack(vpkswus);
    case op_pslldq: return shift_bytes(true);
    case op_psrldq: return shift_bytes(false);
    case op_palignr: return aligned_bytes();
    case op_pshufb: return chosen_bytes();

    case op_pmullw: return with_zero(vmladduhm);
    case op_pmaddwd: return with_zero(vmsumshm);         // four times -32768 gives 80000000 on both, p. 1602
    case op_pmulhw: return high_product(vmulesh, vmulosh);
    case op_pmulhuw: return high_product(vmuleuh, vmulouh);
    case op_pmulhrsw: return rounded_products();
    case op_pmaddubsw: return byte_products();
    case op_psadbw: return differences();
    case op_pabsb: return magnitude(vsububm, vmaxsb);
    case op_pabsw: return magnitude(vsubuhm, vmaxsh);
    case op_pabsd: return magnitude(vsubuwm, vmaxsw);
    case op_psignb: return signs(vcmpgtsb, vsububm, vcmpequb);
    case op_psignw: return signs(vcmpgtsh, vsubuhm, vcmpequh);
    case op_psignd: return signs(vcmpgtsw, vsubuwm, vcmpequw);
    case op_phaddw: return horizontal(16, vadduhm);
    case op_phaddd: return horizontal(32, vadduwm);
    case op_phaddsw: return horizontal(16, vaddshs);
    case op_phsubw: return horizontal(16, vsubuhm);
    case op_phsubd: return horizontal(32, vsubuwm);
    case op_phsubsw: return horizontal(16, vsubshs);

    case op_psllw: return shift(16, vslh, false);
    case op_pslld: return shift(32, vslw, false);
    case op_psllq: return shift(64, vsld, false);
    case op_psrlw: return shift(16, vsrh, false);
    case op_psrld: return shift(32, vsrw, false);
    case op_psrlq: return shift(64, vsrd, false);
    case op_psraw: return shift(16, vsrah, true);
    case op_psrad: return shift(32, vsraw, true);

    case op_pblendvb: return chosen(8);
    case op_blendvps: return chosen(32);
    case op_blendvpd: return chosen(64);
    case op_pblendw: return blend(16);
    case op_blendps: return blend(32);
    case op_blendpd: return blend(64);
    case op_ptest: return test();
    case op_pmovsxbw: return extended(8, 16, true);
    case op_pmovsxbd: return extended(8, 32, true);
    case op_pmovsxbq: return extended(8, 64, true);
    case op_pmovsxwd: return extended(16, 32, true);
    case op_pmovsxwq: return extended(16, 64, true);
    case op_pmovsxdq: return extended(32, 64, true);
    case op_pmovzxbw: return extended(8, 16, false);
    case op_pmovzxbd: return extended(8, 32, false);
    case op_pmovzxbq: return extended(8, 64, false);
    case op_pmovzxwd: return extended(16, 32, false);
    case op_pmovzxwq: return extended(16, 64, false);
    case op_pmovzxdq: return extended(32, 64, false);
    default: return false;
    }
}

}  // namespace

// Each instruction with an MMX register, one that only reads too, makes all registers valid and TOP 0; emms makes all empty
// and TOP 0 (p. 3659 to 3661). A pending x87 exception comes first, as #MF (p. 986). In a row of them the first one does it.
bool maker::vector_instruction() {
    if (left_to_routine(i->op))
        return by_routine();
    if (of_pairs(i->op))
        return floating_point();
    const vectors v(*this);
    if (!v.mmx && i->op != op_emms)
        return v.make();
    constexpr s64 status = __builtin_offsetof(state, x87_status), tag = __builtin_offsetof(state, x87_tag);
    constexpr u32 top = 0x3800;
    if (!calm) {
        ld(c, 0, status, state_register);
        andi_(c, 0, 0, x87_es);
        trap_if(is_eq, false, floating_point_error);
        calm = true;
    }
    if (i->op != op_emms && !v.make())
        return false;
    if (!in_mmx) {
        ld(c, 0, status, state_register);
        andi_(c, 0, 0, 0xFFFF & ~top);
        std(c, 0, status, state_register);
    }
    if (!in_mmx || i->op == op_emms) {
        li(c, 0, i->op == op_emms ? 0 : 0xFF);
        std(c, 0, tag, state_register);
    }
    in_mmx = i->op != op_emms;
    return true;
}

}  // namespace p18
