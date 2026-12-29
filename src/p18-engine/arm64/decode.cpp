#include "insn.h"

namespace p18::arm64 {

namespace {

struct row {
    u32 mask, value, mask_2, value_2;
    u16 op;
    u8 family, layout;
};

#define FAMILY(name)
#define LAYOUT(name)
#define OP(name)
#define FORM(name, text, op, family, layout, mask, value, mask_2, value_2) {mask, value, mask_2, value_2, op_##op, family_##family, layout_##layout},
constexpr row rows[] = {
#include "forms.inc"
};
#undef FORM
#define FORM(name, text, op, family, layout, mask, value, mask_2, value_2)
#define BUCKETS
#include "forms.inc"

constexpr u32 field(u32 w, u32 high, u32 low) { return w >> low & ((2u << (high - low)) - 1); }
constexpr s64 with_sign(u64 v, u32 bits) { return s64(v << (64 - bits)) >> (64 - bits); }
constexpr u8 or_zero(u32 r) { return r == 31 ? u8(zero) : u8(r); }

// ARM, shared pseudocode function DecodeBitMasks: a run of ones, turned, repeated over the register. False when reserved.
bool bit_mask(u32 n, u32 imms, u32 immr, u32 size, u64 *out) {
    if (size == 32 && n)
        return false;
    u32 key = n << 6 | (~imms & 63), length = 6;
    while (length && !(key >> length & 1))
        length--;
    if (length < 1)
        return false;
    const u32 element = 1u << length, s = imms & (element - 1), r = immr & (element - 1);
    if (s == element - 1)
        return false;
    u64 ones = (u64{2} << s) - 1;                        // s is 62 at most
    if (r)
        ones = ones >> r | ones << (element - r);
    if (element < 64)
        ones &= (u64{1} << element) - 1;
    for (u32 at = element; at < 64; at *= 2)
        ones |= ones << at;
    *out = size == 32 ? u32(ones) : ones;
    return true;
}

// Loads and stores of one register: the size and opc fields say how much is moved, and into what.
bool one_register(u32 w, insn &i) {
    const u32 size = field(w, 31, 30), opc = field(w, 23, 22);
    i.vector = u8(field(w, 26, 26));
    i.rd = i.vector ? u8(field(w, 4, 0)) : or_zero(field(w, 4, 0));
    i.rn = u8(field(w, 9, 5));
    if (i.op == op_prfm) {
        i.bits = 64;
        i.rd = u8(field(w, 4, 0));
        return true;
    }
    i.bits = u8(8u << (i.vector ? size | (opc & 2) << 1 : size));
    i.sign = !i.vector && opc >= 2;
    i.size = i.vector ? 0 : i.sign ? (opc == 2 ? 64 : 32) : size == 3 ? 64 : 32;
    return true;
}

u32 scale(const insn &i) { return u32(__builtin_ctz(i.bits)) - 3; }

// A register for each layout; what the word's form leaves free but an instruction may not have gives false.
bool operands(u32 w, insn &i) {
    const u32 rd = field(w, 4, 0), rn = field(w, 9, 5), rm = field(w, 20, 16), ra = field(w, 14, 10);
    i.size = field(w, 31, 31) ? 64 : 32;
    const bool wide = i.size == 64;
    i.rd = or_zero(rd), i.rn = or_zero(rn), i.rm = or_zero(rm), i.ra = or_zero(ra);
    switch (i.layout) {
    // numbers
    case layout_extract:
        i.amount = u8(field(w, 15, 10));
        return wide || i.amount < 32;
    case layout_pcreladdr:
        i.size = 64;
        i.value = with_sign(field(w, 23, 5) << 2 | field(w, 30, 29), 21);
        if (i.op == op_adrp)
            i.value *= 4096;
        return true;
    case layout_addsub_imm:
        i.rn = u8(rn);
        if (i.op == op_add || i.op == op_sub)
            i.rd = u8(rd);
        i.amount = field(w, 22, 22) ? 12 : 0;
        i.value = s64(field(w, 21, 10)) << i.amount;
        return true;
    case layout_log_imm: {
        if (i.op != op_ands)
            i.rd = u8(rd);
        u64 mask = 0;
        const bool good = bit_mask(field(w, 22, 22), field(w, 15, 10), field(w, 21, 16), i.size, &mask);
        i.value = s64(mask);
        return good;
    }
    case layout_movewide:
        i.amount = u8(16 * field(w, 22, 21));
        i.value = s64(u64{field(w, 20, 5)} << i.amount);
        return wide || i.amount < 32;
    case layout_bitfield:
        i.amount = u8(field(w, 21, 16));
        i.value = field(w, 15, 10);
        return wide || (i.amount < 32 && i.value < 32);
    case layout_dp_2src:
        if (i.op == op_pacga)
            i.rm = u8(rm);
        if (i.op >= op_crc32b && i.op <= op_crc32x)
            i.size = 32;
        return true;
    case layout_dp_1src:
        if (i.op == op_sign && !field(w, 13, 13))        // pacia x0, sp, but paciza x0
            i.rn = u8(rn);
        return true;
    case layout_log_shift:
    case layout_addsub_shift:
        i.shift = u8(field(w, 23, 22));
        i.amount = u8(field(w, 15, 10));
        return (wide || i.amount < 32) && (i.layout == layout_log_shift || i.shift != shift_ror);
    case layout_addsub_ext:
        i.rn = u8(rn);
        if (i.op == op_add || i.op == op_sub)
            i.rd = u8(rd);
        i.extend = u8(field(w, 15, 13));
        i.amount = u8(field(w, 12, 10));
        return i.amount <= 4;
    case layout_rmif:
        i.amount = u8(field(w, 20, 15));
        i.nzcv = u8(field(w, 3, 0));
        return true;
    case layout_condcmp_reg:
    case layout_condcmp_imm:
        i.condition = u8(field(w, 15, 12));
        i.nzcv = u8(field(w, 3, 0));
        i.value = rm;
        return true;
    case layout_condsel:
        i.condition = u8(field(w, 15, 12));
        return true;
    case layout_addsub_carry:
    case layout_setf:
    case layout_dp_3src:
        return true;

    // branches
    case layout_condbranch:
        i.condition = u8(field(w, 3, 0));
        i.value = with_sign(field(w, 23, 5), 19) * 4;
        return true;
    case layout_branch_imm:
        i.size = 64;
        i.value = with_sign(field(w, 25, 0), 26) * 4;
        return true;
    case layout_compbranch:
        i.value = with_sign(field(w, 23, 5), 19) * 4;
        return true;
    case layout_testbranch:
        i.amount = u8(field(w, 31, 31) << 5 | field(w, 23, 19));
        i.value = with_sign(field(w, 18, 5), 14) * 4;
        return true;
    case layout_branch_reg:
        i.size = 64;
        i.rm = u8(rd);                                   // braa x0, sp: the modifier, in the place of rd
        return i.op != op_eret && i.op != op_eretaa && i.op != op_eretab && i.op != op_drps;     // not for a program

    // accesses
    case layout_loadlit: {
        const u32 opc = field(w, 31, 30);
        i.vector = u8(field(w, 26, 26));
        i.value = with_sign(field(w, 23, 5), 19) * 4;
        i.bits = u8(i.vector ? 32u << opc : opc == 1 ? 64 : 32);
        i.size = i.vector ? 0 : opc == 0 ? 32 : 64;
        i.sign = !i.vector && opc == 2;
        if (i.vector || i.op == op_prfm)
            i.rd = u8(rd);
        return true;
    }
    case layout_ldstnapair_offs:
    case layout_ldstpair_post:
    case layout_ldstpair_off:
    case layout_ldstpair_pre: {
        const u32 opc = field(w, 31, 30);
        i.vector = u8(field(w, 26, 26));
        i.bits = u8(i.vector ? 32u << opc : opc == 2 ? 64 : 32);
        i.sign = !i.vector && opc == 1;
        i.size = i.vector ? 0 : opc == 0 ? 32 : 64;
        if (i.vector)
            i.rd = u8(rd), i.ra = u8(ra);
        i.rn = u8(rn);
        i.value = with_sign(field(w, 21, 15), 7) * (i.bits / 8);
        i.index = i.layout == layout_ldstpair_post ? index_post : i.layout == layout_ldstpair_pre ? index_pre : index_offset;
        return true;
    }
    case layout_ldst_unscaled:
    case layout_ldst_unpriv:
    case layout_ldst_immpost:
    case layout_ldst_immpre:
        i.value = with_sign(field(w, 20, 12), 9);
        i.index = i.layout == layout_ldst_immpost ? index_post : i.layout == layout_ldst_immpre ? index_pre : index_offset;
        return one_register(w, i);
    case layout_ldst_pos:
        one_register(w, i);
        i.value = s64{field(w, 21, 10)} << scale(i);
        return true;
    case layout_ldst_regoff:
        one_register(w, i);
        i.extend = u8(field(w, 15, 13));
        i.amount = u8(field(w, 12, 12) ? scale(i) : 0);
        return i.extend & 2;
    case layout_ldst_pac:
        i.bits = i.size = 64;
        i.rn = u8(rn);
        i.value = with_sign(field(w, 22, 22) << 9 | field(w, 20, 12), 10) * 8;
        i.index = field(w, 11, 11) ? index_pre : index_offset;
        return true;
    case layout_memop:
    case layout_comswap:
    case layout_comswappr:
    case layout_ldstexclr:
    case layout_ldstexclp:
    case layout_ldstord:
    case layout_ldapstl_unscaled: {
        const u32 size = field(w, 31, 30);
        i.bits = u8(8u << size);
        i.rn = u8(rn);
        i.size = size == 3 ? 64 : 32;
        const bool pair = i.layout == layout_comswappr || i.layout == layout_ldstexclp;
        if (pair)
            i.bits = i.size = field(w, 30, 30) ? 64 : 32;
        if (i.layout == layout_ldapstl_unscaled) {
            const u32 opc = field(w, 23, 22);
            i.sign = opc >= 2;
            i.size = i.sign ? (opc == 2 ? 64 : 32) : i.size;
            i.value = with_sign(field(w, 20, 12), 9);
            i.order = i.op == op_store ? order_release : order_acquire_pc;
        } else if (i.layout == layout_memop) {
            i.order = u8((field(w, 23, 23) ? order_acquire : 0) | (field(w, 22, 22) ? order_release : 0));
            if (i.op == op_load)
                i.order = order_acquire_pc;
            else if (rd == 31)                           // ARM C6.2, LDADD: "acquire = (A == '1' && Rt != '11111')"
                i.order &= order_release;
        } else if (i.layout == layout_comswap || i.layout == layout_comswappr) {
            i.order = u8((field(w, 22, 22) ? order_acquire : 0) | (field(w, 15, 15) ? order_release : 0));
            if (pair && (rd | rm) & 1)
                return false;
        } else if (i.layout == layout_ldstord || field(w, 15, 15)) {       // ldlar and stllr too, whose region is all of memory
            i.order = i.op == op_load || i.op == op_load_exclusive || i.op == op_load_exclusive_pair ? order_acquire : order_release;
        }
        return true;
    }

    // the system
    case layout_exception:
        i.value = field(w, 20, 5);
        return i.op == op_svc || i.op == op_brk || i.op == op_hlt;       // the others are not for a program
    case layout_perm_undef:
        return false;
    case layout_hints:
    case layout_barriers:
        i.value = field(w, 11, 5);
        return true;
    case layout_pstate:
    case layout_systeminstrs:
    case layout_systemmove:
        i.size = 64;
        i.value = field(w, 20, 5);
        return true;
    default:
        return true;                                     // read by the rows of floats and vectors
    }
}

}  // namespace

void decode(u32 w, insn *out) {
    *out = {};
    out->word = w;
    out->form = forms;
    out->family = families;
    out->extend = no_extension;
    out->exception = invalid_opcode;
    const u32 bucket = field(w, 30, 21);
    for (u32 k = bucket_first[bucket]; k < bucket_first[bucket + 1]; k++) {
        const row &r = rows[bucket_forms[k]];
        if ((w & r.mask) != r.value || (r.mask_2 && (w & r.mask_2) == r.value_2))
            continue;
        out->form = bucket_forms[k];
        out->op = r.op;
        out->family = r.family;
        out->layout = r.layout;
        if (operands(w, *out))
            out->exception = none;
        return;
    }
}

}  // namespace p18::arm64
