// The decoder of the translation engine (analysis/translation-engine.md "Decoder"): the bytes of one x86-64 or i386
// instruction to a record of fixed size. It is a function of the bytes and the mode alone, allocates nothing, needs no
// library, and gives the same record on a big-endian host.
#pragma once

namespace p18 {

using u8 = unsigned char;
using u16 = unsigned short;
using u32 = unsigned int;
using s64 = long long;
using u64 = unsigned long long;
static_assert(sizeof(u16) == 2 && sizeof(u32) == 4 && sizeof(u64) == 8);

// Operations: named as the column "mnemonic" of instructions.tsv. Operations whose name stands twice there (movsd and
// cmpsd, string and SSE) have two enumerators. Where one opcode has a name for each operand or address size, the names
// follow each other in ops.inc in the order 16, 32, 64 bits; the sixteen of jcc, setcc and cmovcc stand in the order of
// their condition numbers, so that `op - op_jo` is the condition.
enum operation : u16 {
#define OP(name, text) op_##name,
#include "ops.inc"
#undef OP
    operations
};

// Families: the column "family" of instructions.tsv. `system` is what that table leaves out.
enum family : u8 {
#define FAMILY(name) family_##name,
#include "families.inc"
#undef FAMILY
    families
};

// What came of the bytes. Only `none` is an instruction to translate.
enum exception : u8 {
    none,
    invalid_opcode,       // #UD: not an instruction of the presented processor; length 0
    general_protection,   // #GP: an instruction of the family `system`, decoded whole, or longer than 15 bytes (length 0)
    more_bytes,           // the instruction goes on past the bytes given; length 0. The caller fetches or faults there
};

enum mode : u8 { mode_32 = 32, mode_64 = 64 };

enum operand_kind : u8 {
    no_operand,
    gpr,                  // reg 0 to 15; high: bits 8 to 15 of reg 0 to 3 (AH, CH, DH, BH)
    segment_register,     // reg as `segment`
    control_register,
    debug_register,
    x87_register,         // reg: i of ST(i)
    mmx_register,
    xmm_register,
    memory,               // segment:[base + index * scale + value], cut to insn::address_size bits
    immediate,            // value; size is that of the encoding, value already extended as the instruction does
    relative,             // value: from the end of the instruction to the target, which is cut to insn::size bits
    far_pointer,          // value: offset, and the selector in the 16 bits above it (from bit `size` - 16)
};

enum segment : u8 { seg_es, seg_cs, seg_ss, seg_ds, seg_fs, seg_gs, no_segment = 0xFF };
enum : u8 { base_rip = 16, no_register = 0xFF };   // base_rip: relative to the end of the instruction

struct operand {
    u8 kind;
    u8 reg;               // memory: the base, base_rip or no_register
    u8 index;             // memory: no_register when there is none
    u8 scale;             // memory: 1, 2, 4, 8
    u8 segment;           // memory: the one in effect. In 64-bit mode only FS and GS have a base
    u8 high;              // gpr: 1 for AH, CH, DH, BH
    u16 size;             // bits; 0 for the operand of lea and invlpg, which is an address only
    s64 value;            // displacement, immediate or distance
};

enum prefix : u8 {        // the prefixes that matter to the instruction found
    prefix_lock = 1,
    prefix_rep = 2,       // F3 before a string instruction: rep, or repe for cmps and scas
    prefix_repne = 4,     // F2 before a string instruction
};

struct insn {
    u16 op;               // operation
    u8 family;
    u8 exception;
    u8 length;            // bytes, prefixes included
    u8 size;              // the operand size in effect: 8, 16, 32 or 64 bits
    u8 address_size;      // 16, 32 or 64 bits; the size of the counter of rep, loop and jcxz too
    u8 prefixes;
    u8 segment;           // the override in effect or no_segment, for xlatb, maskmovq and maskmovdqu, whose memory
                          // operand is implied. In 64-bit mode an override other than FS and GS has no effect
    u8 count;             // operands
    operand operands[4];  // in the order of the manual, the destination first
};

// Decodes the instruction at `code`, of which `available` bytes may be read; 15 are always enough.
void decode(const u8 *code, u32 available, mode m, insn *out);

// Names for reports and tests.
const char *operation_name(u32 op);
const char *family_name(u32 family);

}  // namespace p18
