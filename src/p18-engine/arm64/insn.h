// The decoder of arm64 (A64) instructions: one word to a record of fixed size. It is a function of the word alone, allocates
// nothing, needs no library, and gives the same record on a host of either byte order. The caller reads the word: guest code is
// little-endian. forms.inc has the forms, made from Arm's machine-readable description; "ARM" is the Arm Architecture
// Reference Manual for A-profile, DDI 0487 N.a.a, cited by section.
//
// The presented processor is the Apple M1, the first one of macOS on arm64: Armv8.5 without BTI, MTE and SVE, with the features
// tools/p18-engine/arm64/forms.py lists. A word of a later one is "not an instruction".
#pragma once
#include "../decode/insn.h"

namespace p18::arm64 {

enum form : u16 {
#define FORM(name, text, op, family, layout, mask, value, mask_2, value_2) form_##name,
#define FAMILY(name)
#define LAYOUT(name)
#define OP(name)
#include "forms.inc"
#undef FORM
    forms
};

enum operation : u16 {
#undef OP
#define FORM(name, text, op, family, layout, mask, value, mask_2, value_2)
#define OP(name) op_##name,
#include "forms.inc"
#undef OP
    operations
};

enum family : u8 {
#undef FAMILY
#define OP(name)
#define FAMILY(name) family_##name,
#include "forms.inc"
#undef FAMILY
    families
};

// The class of an encoding, by Arm's name of it: which fields the word has.
enum layout : u8 {
#undef LAYOUT
#define FAMILY(name)
#define LAYOUT(name) layout_##name,
#include "forms.inc"
#undef LAYOUT
#undef FAMILY
#undef FORM
#undef OP
    layouts
};

enum : u8 { sp = 31, zero = 0xFF };                   // registers: 0 to 30, the stack pointer, the zero register
enum : u8 { no_element = 0xFF };
enum shift : u8 { shift_lsl, shift_lsr, shift_asr, shift_ror };
enum extension : u8 { ext_uxtb, ext_uxth, ext_uxtw, ext_uxtx, ext_sxtb, ext_sxth, ext_sxtw, ext_sxtx, no_extension = 0xFF };
enum indexing : u8 { index_offset, index_pre, index_post };        // pre and post write the base register
enum ordering : u8 { order_none = 0, order_acquire = 1, order_release = 2, order_acquire_pc = 4 };      // pc: LDAPR's

struct insn {
    u32 word;
    u16 form, op;
    u8 family, layout;
    u8 exception;         // none or invalid_opcode, as decode/insn.h has them
    u8 size;              // 32 or 64: the registers' part; of a load what the register gets, of a branch the tested register
    u8 rd;                // the destination, or the register that is loaded or stored (Rt); prfm: the operation
    u8 rn;                // the first operand, or the base
    u8 rm;                // the second operand, the offset, or Rs of an atomic or exclusive one
    u8 ra;                // the third operand, or the second register of a pair (Rt2)
    u8 bits;              // an access: of one register, 8 to 128
    u8 vector;            // an access: rd and ra are SIMD&FP registers
    u8 sign;              // a load: the number is extended by its sign
    u8 index;             // indexing
    u8 order;             // of ordering
    u8 shift, amount;     // of rm; amount also that of a wide immediate, immr of bfm, the bit of tbz
    u8 extend;            // of rm: extension, then `amount` to the left; no_extension: shift
    u8 condition, nzcv;   // nzcv: ccmp's flags, rmif's mask
    // of vector and floating-point instructions, whose rd, rn, rm and ra are SIMD&FP registers where the assembly says so
    u8 lane;              // bits of a lane; where wide and narrow lanes meet, of the narrow ones; of fmov with the upper half 64
    u8 whole;             // all 128 bits of the registers, else the low 64; of an instruction with narrow lanes: their upper half
    u8 scalar;            // the lowest lane alone
    u8 element;           // the lane that is meant: of rm, rn (dup, smov, umov), rd (ins) or a structure's; no_element
    u8 element_2;         // ins from a vector: the lane of rn
    u8 count;             // registers of a list
    u8 rotation;          // fcadd, fcmla: in quarters of a turn
    s64 value;            // the immediate, extended and shifted as the instruction does; the distance of a branch, adr or literal; of
                          // a vector's immediate 64 bits as they come to lie in each half, before mvni and bic turn them;
                          // system: op0:op1:CRn:CRm:op2, or CRm, or the number of an exception
};

void decode(u32 word, insn *out);

// Names for reports and tests.
const char *form_name(u32 form);
const char *form_mnemonic(u32 form);
const char *family_name(u32 family);

}  // namespace p18::arm64
