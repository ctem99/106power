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

// ARM, shared pseudocode function VFPExpandImm: a sign, three bits of exponent and four of fraction as a number of `bits`.
u64 float_immediate(u32 v, u32 bits) {
    const u32 exponent = bits == 16 ? 5 : bits == 32 ? 8 : 11, fraction = bits - exponent - 1;
    const u64 upper = v >> 6 & 1 ? (u64{1} << (exponent - 3)) - 1 : u64{1} << (exponent - 3);        // NOT(b) : b : b ...
    return u64{v >> 7 & 1} << (bits - 1) | (upper << 2 | (v >> 4 & 3)) << fraction | u64{v & 15} << (fraction - 4);
}

u64 repeated(u64 v, u32 bits) {
    for (; bits < 64; bits *= 2)
        v |= v << bits;
    return v;
}

// ARM, shared pseudocode function AdvSIMDExpandImm, before the inversion of mvni and bic; sets the lane.
u64 vector_immediate(u32 w, insn &i) {
    const u32 mode = field(w, 15, 12), v = field(w, 18, 16) << 5 | field(w, 9, 5);
    i.lane = mode < 8 || mode == 12 || mode == 13 ? 32 : mode < 12 ? 16 : 8;
    if (mode < 8)
        return repeated(u64{v} << 8 * (mode >> 1), 32);
    if (mode < 12)
        return repeated(u64{v} << 8 * (mode >> 1 & 1), 16);
    if (mode < 14)
        return repeated(mode == 12 ? u64{v} << 8 | 0xFF : u64{v} << 16 | 0xFFFF, 32);
    if (mode == 14 && !field(w, 29, 29))
        return repeated(v, 8);
    if (mode == 14) {
        i.lane = 64;
        u64 all = 0;
        for (u32 k = 0; k < 8; k++)
            all |= v >> k & 1 ? u64{0xFF} << 8 * k : 0;
        return all;
    }
    i.lane = field(w, 29, 29) ? 64 : field(w, 11, 11) ? 16 : 32;
    return repeated(float_immediate(v, i.lane), i.lane);
}

// The lane of rm that an instruction "by element" takes. False where the word has bits for none.
bool by_element(u32 w, insn &i) {
    const u32 h = field(w, 11, 11), l = field(w, 21, 21), m = field(w, 20, 20);
    i.rm = u8(field(w, 20, 16));
    if (i.lane == 16) {
        i.element = u8(h << 2 | l << 1 | m);
        i.rm &= 15;
    } else if (i.lane == 32) {
        i.element = u8(h << 1 | l);
    } else {
        i.element = u8(h);
        return !l;
    }
    return true;
}

// Shifts by a constant: the highest bit of immh says how wide a lane is, the rest how far.
void shift_by(u32 w, bool left, insn &i) {
    const u32 all = field(w, 22, 16);
    u32 lane = 64;
    while (lane > 8 && all < lane)
        lane /= 2;
    i.lane = u8(lane);
    i.amount = u8(left ? all - lane : 2 * lane - all);
}

bool list_of_structures(u32 w, insn &i) {
    i.rd = u8(field(w, 4, 0)), i.rn = u8(field(w, 9, 5));
    i.lane = u8(8u << field(w, 11, 10));
    i.vector = 1;
    const bool post = i.layout == layout_asisdlsep || i.layout == layout_asisdlsop;
    u32 bytes;
    if (i.layout == layout_asisdlse || i.layout == layout_asisdlsep) {
        const u32 opcode = field(w, 15, 12);
        i.count = opcode < 3 ? 4 : opcode < 7 ? 3 : opcode == 7 ? 1 : 2;
        bytes = i.count * (i.whole ? 16u : 8u);
        if (i.lane == 64 && !i.whole && !(opcode & 2))
            return false;
    } else {
        const u32 kind = field(w, 15, 14), size = field(w, 11, 10), place = u32{i.whole} << 3 | field(w, 12, 12) << 2 | size;
        i.count = u8((field(w, 13, 13) << 1 | field(w, 21, 21)) + 1);
        if (kind < 3) {
            const u32 log = kind == 2 && size & 1 ? 3 : kind;
            i.lane = u8(8u << log);
            i.element = u8(place >> log);
        }
        bytes = i.count * i.lane / 8;
    }
    i.rm = zero;
    if (post) {
        i.index = index_post;
        const u32 rm = field(w, 20, 16);
        if (rm == 31)
            i.value = bytes;
        else
            i.rm = u8(rm);
    }
    return true;
}

// Vector and floating-point instructions: registers are the numbers of the word, but where one is a general register.
bool vector_operands(u32 w, insn &i) {
    const u32 size = field(w, 23, 22), type = size == 0 ? 32 : size == 1 ? 64 : size == 3 ? 16 : 0, opcode = field(w, 15, 11);
    const bool single = field(w, 22, 22), sign = field(w, 29, 29);
    i.whole = u8(field(w, 30, 30));
    i.element = no_element;
    i.rd = u8(field(w, 4, 0)), i.rn = u8(field(w, 9, 5)), i.rm = u8(field(w, 20, 16)), i.ra = u8(field(w, 14, 10));
    i.size = 0;
    const u8 integer = u8(8u << size), number = single ? 64 : 32;
    auto full = [&] { return i.lane != 64 || i.whole || i.scalar; };       // no register of one lane of 64 bits but as a scalar
    switch (i.layout) {
    case layout_asisdlse:
    case layout_asisdlsep:
    case layout_asisdlso:
    case layout_asisdlsop: return list_of_structures(w, i);

    // one number
    case layout_float2int:
    case layout_float2fix: {
        i.scalar = 1, i.whole = 0;
        i.size = field(w, 31, 31) ? 64 : 32;
        i.lane = u8(type ? type : 64);
        const bool to_general = i.op != op_scvtf && i.op != op_ucvtf && (i.op != op_fmov || !field(w, 16, 16));
        if (to_general)
            i.rd = or_zero(i.rd);
        else
            i.rn = or_zero(i.rn);
        if (!type)
            i.element = 1;                               // fmov x0, v1.d[1]
        if (i.layout == layout_float2fix)
            i.amount = u8(64 - field(w, 15, 10));
        return i.layout == layout_float2int || i.amount <= i.size;
    }
    case layout_floatdp1:
    case layout_floatdp2:
    case layout_floatdp3:
    case layout_floatcmp:
    case layout_floatccmp:
    case layout_floatsel:
    case layout_floatimm:
        i.scalar = 1, i.whole = 0;
        i.lane = u8(type);
        i.condition = u8(field(w, 15, 12));
        i.nzcv = u8(field(w, 3, 0));
        if (i.layout == layout_floatimm)
            i.value = s64(float_immediate(field(w, 20, 13), type));
        return true;

    // half precision
    case layout_asisdsamefp16:
    case layout_asisdmiscfp16: i.scalar = 1, i.whole = 0; [[fallthrough]];
    case layout_asimdsamefp16:
    case layout_asimdmiscfp16: i.lane = 16; return true;

    // three registers
    case layout_asisdsame:
    case layout_asimdsame: {
        i.scalar = i.layout == layout_asisdsame;
        if (i.scalar)
            i.whole = 0;
        if (opcode >= 24) {                              // floating point; fmlal and fmlsl have lanes of 16 bits and of 32
            i.lane = i.op == op_fmlal || i.op == op_fmlal2 || i.op == op_fmlsl || i.op == op_fmlsl2 ? 16 : number;
            return full();
        }
        i.lane = opcode == 3 ? 8 : integer;
        if (opcode == 22)                                // sqdmulh, sqrdmulh
            return size == 1 || size == 2;
        if (opcode == 19 && sign)                        // pmul
            return size == 0;
        const bool to_64 = opcode == 3 || opcode == 1 || (opcode >= 5 && opcode < 12) || opcode == 16 || opcode == 17 || opcode == 23;
        return full() && (to_64 || size < 3);
    }
    case layout_asisdsame2:
    case layout_asisddiff: i.scalar = 1, i.whole = 0; [[fallthrough]];
    case layout_asimdsame2:
    case layout_asimddiff:
        i.lane = integer;
        if (i.op == op_fcadd || i.op == op_fcmla) {
            i.rotation = u8(i.op == op_fcadd ? 1 + 2 * field(w, 12, 12) : field(w, 12, 11));
            return size && full();
        }
        if (i.op == op_sdot || i.op == op_udot) {
            i.lane = 8;
            return size == 2;
        }
        if (i.op == op_pmull)
            return size == 0 || size == 3;
        return size < 3 && (i.layout == layout_asimddiff && i.op != op_sqdmlal && i.op != op_sqdmlsl && i.op != op_sqdmull ? true : size > 0);
    case layout_asisdelem:
    case layout_asimdelem: {
        i.scalar = i.layout == layout_asisdelem;
        if (i.scalar)
            i.whole = 0;
        if (i.op == op_fmlal || i.op == op_fmlal2 || i.op == op_fmlsl || i.op == op_fmlsl2) {
            i.lane = 16;
            return by_element(w, i);
        }
        if (i.op == op_fmla || i.op == op_fmls || i.op == op_fmul || i.op == op_fmulx) {
            i.lane = field(w, 23, 23) ? number : 16;
            return by_element(w, i) && full();
        }
        if (i.op == op_fcmla) {                          // the element is a pair of lanes
            i.lane = integer;
            i.rotation = u8(field(w, 14, 13));
            const u32 h = field(w, 11, 11), l = field(w, 21, 21);
            i.element = u8(size == 1 ? h << 1 | l : h);
            return size == 1 ? i.whole || !h : size == 2 && !l && i.whole;
        }
        if (i.op == op_sdot || i.op == op_udot) {
            i.lane = 32;
            const bool good = by_element(w, i);
            i.lane = 8;
            return good && size == 2;
        }
        i.lane = integer;
        return (size == 1 || size == 2) && by_element(w, i);
    }

    // two registers
    case layout_asisdmisc:
    case layout_asimdmisc:
        i.scalar = i.layout == layout_asisdmisc;
        if (i.scalar)
            i.whole = 0;
        i.lane = integer;
        switch (i.op) {
        case op_rev64: case op_saddlp: case op_uaddlp: case op_sadalp: case op_uadalp: case op_cls: case op_clz:
        case op_xtn: case op_sqxtn: case op_sqxtun: case op_uqxtn: case op_shll: return size < 3;
        case op_rev32: return size < 2;
        case op_rev16: case op_cnt: return size == 0;
        case op_not: case op_rbit: i.lane = 8; return true;
        case op_suqadd: case op_usqadd: case op_sqabs: case op_sqneg: case op_abs: case op_neg:
        case op_cmgt: case op_cmge: case op_cmeq: case op_cmle: case op_cmlt: return full();
        case op_fcvtn: case op_fcvtl: i.lane = single ? 32 : 16; return true;
        case op_fcvtxn: i.lane = 32; return true;
        case op_urecpe: case op_ursqrte: i.lane = 32; return !single;
        default: i.lane = number; return full();
        }
    case layout_asisdpair:
        i.scalar = 1, i.whole = 0;
        i.lane = i.op == op_addp ? 64 : i.form == form_FMAXNMP_asisdpair_only_H || i.form == form_FADDP_asisdpair_only_H || i.form == form_FMAXP_asisdpair_only_H ||
                 i.form == form_FMINNMP_asisdpair_only_H || i.form == form_FMINP_asisdpair_only_H ? 16 : number;
        return true;
    case layout_asimdall:
        if (i.op == op_fmaxnmv || i.op == op_fmaxv || i.op == op_fminnmv || i.op == op_fminv) {
            i.lane = sign ? 32 : 16;
            return !sign || (i.whole && !single);
        }
        i.lane = integer;
        return size < 2 || (size == 2 && i.whole);

    // lanes
    case layout_asisdone:
    case layout_asimdins: {
        const u32 all = field(w, 20, 16);
        if (!(all & 15))
            return false;
        const u32 log = u32(__builtin_ctz(all));
        i.lane = u8(8u << log);
        i.element = u8(all >> (log + 1));
        i.rm = zero;
        if (i.layout == layout_asisdone) {
            i.scalar = 1, i.whole = 0;
            return true;
        }
        if (i.op == op_ins) {
            if (sign)
                i.element_2 = u8(field(w, 14, 11) >> log);
            else
                i.rn = or_zero(i.rn);
            return true;
        }
        if (i.op == op_umov || i.op == op_smov) {
            i.size = i.whole ? 64 : 32;
            i.rd = or_zero(i.rd);
            return i.op == op_umov ? i.whole == (log == 3) : log < 2u + i.whole;
        }
        if (field(w, 14, 11) == 1) {                     // dup from a general register
            i.rn = or_zero(i.rn);
            i.element = no_element;
        }
        return full();
    }
    case layout_asimdperm: i.lane = integer; return full();
    case layout_asimdext:
        i.lane = 8;
        i.amount = u8(field(w, 14, 11));
        return i.whole || i.amount < 8;
    case layout_asimdtbl:
        i.lane = 8;
        i.count = u8(field(w, 14, 13) + 1);
        return true;

    // constants
    case layout_asimdimm: i.value = s64(vector_immediate(w, i)); return true;
    case layout_asisdshf:
    case layout_asimdshf: {
        i.scalar = i.layout == layout_asisdshf;
        if (i.scalar)
            i.whole = 0;
        shift_by(w, (opcode >= 10 && opcode < 15) || opcode == 20, i);
        if (opcode >= 28)                                // scvtf, fcvtzs and their kin: the bits of the fraction
            return i.lane >= 16 && full();
        if (opcode >= 16)                                // to narrow lanes, or from them
            return i.lane < 64;
        return i.scalar && opcode != 12 && opcode != 14 ? i.lane == 64 : full();
    }
    default: return false;
    }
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
        return i.family == family_crypto || vector_operands(w, i);       // crypto: read by its own row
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
