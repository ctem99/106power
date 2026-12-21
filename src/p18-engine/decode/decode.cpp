// The decoder: prefixes, the maps of maps.h, ModR/M and SIB, displacement, immediates. SDM is Intel's manual
// (R/docs/x86/325462-sdm-combined.pdf), pages are those of the PDF file.
#include "insn.h"
#include "maps.h"

namespace p18 {
void the_lines_of_an_opcode_are_not_side_by_side();   // no constant expression, and so an error where it is reached

namespace {

using namespace maps;

// The lines of each opcode: they stand side by side in a map, checked here at compile time.
struct lines {
    u16 first, count;
    bool modrm;
};
struct index {
    lines of[256];
};

constexpr bool in_modrm(code c) {
    switch (c.how) {
    case m_E: case m_G: case m_M: case m_RM: case m_RVM: case m_R: case m_S: case m_C: case m_D: case m_P: case m_Q:
    case m_N: case m_V: case m_W: case m_U: case m_sti:
        return true;
    default:
        return false;
    }
}

template <u32 N> consteval index lines_of(const entry (&map)[N]) {
    index x{};
    for (u32 i = 0; i < N; i++) {
        const entry &e = map[i];
        lines &l = x.of[e.opcode];
        if (l.count == 0)
            l.first = i;
        else if (l.first + l.count != i)
            the_lines_of_an_opcode_are_not_side_by_side();
        l.count++;
        if (e.modrm.kind != x_free || in_modrm(e.operands[0]) || in_modrm(e.operands[1]))
            l.modrm = true;
    }
    return x;
}

constexpr index one_byte_lines = lines_of(one_byte), two_byte_lines = lines_of(two_byte), three_38_lines = lines_of(three_38),
                three_3A_lines = lines_of(three_3A), x87_lines = lines_of(x87_map);

// Reads the instruction byte by byte. A processor refuses the sixteenth byte (SDM p. 624: "instruction-size limit of 15
// bytes"), and one that was not given is asked for; what is read after either is of no account.
struct reader {
    const u8 *code;
    u32 available, at;
    u8 stop;

    u8 byte() {
        if (stop != none)
            return 0;
        if (at == 15) {
            stop = general_protection;
            return 0;
        }
        if (at == available) {
            stop = more_bytes;
            return 0;
        }
        return code[at++];
    }
    u64 number(u32 bits) {       // little-endian, whatever the host is
        u64 v = 0;
        for (u32 i = 0; i < bits; i += 8)
            v |= u64{byte()} << i;
        return v;
    }
    s64 extended(u32 bits) {
        u64 v = number(bits);
        if (bits < 64 && (v >> (bits - 1) & 1))
            v |= ~u64{0} << bits;
        return s64(v);
    }
};

struct state {
    reader in;
    mode m;
    u8 rex, segment, repeat;     // repeat: F2, F3 or 0
    bool size_prefix, address_prefix;
    u8 modrm, mod, middle, rm;
    u16 size, address_size;
    operand memory;
};

u16 bits(const state &s, u8 width) {
    switch (width) {
    case w_b: return 8;
    case w_w: return 16;
    case w_d: return 32;
    case w_q: return 64;
    case w_dq: return 128;
    case w_v: return s.size;
    case w_y: return s.rex & 8 ? 64 : 32;
    case w_z: return s.size == 16 ? 16 : 32;
    case w_yy: return s.rex & 8 ? 128 : 64;
    case w_n: return s.m;
    case w_t: return 80;
    case w_x: return 4096;
    case w_env: return s.size == 16 ? 14 * 8 : 28 * 8;     // SDM Tables A-9, A-17
    case w_sav: return s.size == 16 ? 94 * 8 : 108 * 8;
    case w_p: return s.size + 16;
    case w_s: return s.m == mode_64 ? 80 : 48;
    case w_a: return s.size * 2;
    default: return 0;
    }
}

void clear(operand &o) {
    o.kind = no_operand;
    o.reg = o.index = no_register;
    o.scale = 1;
    o.segment = no_segment;
    o.high = 0;
    o.size = 0;
    o.value = 0;
}

void general(const state &s, operand &o, u8 number, u16 size) {
    o.kind = gpr;
    o.reg = number;
    o.size = size;
    if (size == 8 && s.rex == 0 && number >= 4) {          // SDM p. 626: with any REX SPL, BPL, SIL, DIL instead
        o.reg = number - 4;
        o.high = 1;
    }
}

u8 in_effect(const state &s, u8 usual) { return s.segment == no_segment ? usual : s.segment; }

// The memory operand of ModR/M: SDM Tables 2-1 to 2-3 (pp. 621-623), 2-5 and 2-7 (pp. 626-628).
void address(state &s) {
    operand &o = s.memory;
    clear(o);
    o.kind = memory;
    u8 usual = seg_ds;
    u32 displacement = s.mod == 1 ? 8 : s.mod == 2 ? s.address_size == 16 ? 16 : 32 : 0;
    if (s.address_size == 16) {
        constexpr u8 bases[8] = {3, 3, 5, 5, 6, 7, 5, 3};  // BX+SI, BX+DI, BP+SI, BP+DI, SI, DI, BP, BX
        if (s.mod == 0 && s.rm == 6)
            displacement = 16;
        else {
            o.reg = bases[s.rm];
            if (s.rm < 4)
                o.index = 6 + (s.rm & 1);
            if (o.reg == 5)
                usual = seg_ss;
        }
    } else if (s.rm == 4) {
        u8 sib = s.in.byte(), index = (sib >> 3 & 7) | (s.rex & 2) << 2, base = sib & 7;
        if (index != 4) {
            o.index = index;
            o.scale = 1 << (sib >> 6);
        }
        if (base == 5 && s.mod == 0)                       // whatever REX.B says
            displacement = 32;
        else
            o.reg = base | (s.rex & 1) << 3;
        if (o.reg == 4 || o.reg == 5)
            usual = seg_ss;
    } else if (s.rm == 5 && s.mod == 0) {
        displacement = 32;
        if (s.m == mode_64)
            o.reg = base_rip;
    } else {
        o.reg = s.rm | (s.rex & 1) << 3;
        if (o.reg == 5)
            usual = seg_ss;
    }
    o.segment = in_effect(s, usual);
    if (displacement)
        o.value = s.in.extended(displacement);
}

bool fits(const entry &e, const state &s, u8 column) {
    if (e.column != any && e.column != column)
        return false;
    if ((e.flags & only32 && s.m != mode_32) || (e.flags & only64 && s.m != mode_64) || (e.flags & rex_b && !(s.rex & 1)))
        return false;
    switch (e.modrm.kind) {
    case x_digit: return s.middle == e.modrm.value;
    case x_mem: return s.middle == e.modrm.value && s.mod != 3;
    case x_reg: return s.middle == e.modrm.value && s.mod == 3;
    case x_byte: return s.modrm == e.modrm.value;
    case x_only_mem: return s.mod != 3;
    case x_only_reg: return s.mod == 3;
    default: return true;
    }
}

void numbered(operand &o, u8 kind, u8 number, u16 size) {
    o.kind = kind;
    o.reg = number;
    o.size = size;
}

// Fills one operand; false when there is no such register.
bool fill(state &s, code c, u8 opcode, operand &o) {
    const u8 reg = s.middle | (s.rex & 4) << 1, rm = s.rm | (s.rex & 1) << 3;
    const u16 size = bits(s, c.size);
    const bool in_memory = s.mod != 3;
    clear(o);
    switch (c.how) {
    case m_E: case m_RM: case m_RVM: case m_M: case m_Q: case m_W:
        if (in_memory) {
            o = s.memory;
            o.size = size;
        } else if (c.how == m_Q)
            numbered(o, mmx_register, s.rm, 64);
        else if (c.how == m_W)
            numbered(o, xmm_register, rm, 128);
        else
            general(s, o, rm, c.how == m_RM ? 32 : c.how == m_RVM ? s.size : size);
        break;
    case m_R: general(s, o, rm, size); break;
    case m_G: general(s, o, reg, size); break;
    case m_Z: general(s, o, (opcode & 7) | (s.rex & 1) << 3, size); break;
    case m_acc: numbered(o, gpr, 0, size); break;
    case m_cl: numbered(o, gpr, 1, 8); break;
    case m_dx: numbered(o, gpr, 2, 16); break;
    case m_one: o.kind = immediate, o.size = 8, o.value = 1; break;
    case m_I: o.kind = immediate, o.size = size, o.value = s64(s.in.number(size)); break;
    case m_Is: o.kind = immediate, o.size = size, o.value = s.in.extended(size); break;
    case m_J: o.kind = relative, o.size = size, o.value = s.in.extended(size); break;
    case m_O:                                              // SDM p. 627: as wide as an address
        o.kind = memory, o.size = size, o.segment = in_effect(s, seg_ds), o.value = s64(s.in.number(s.address_size));
        break;
    case m_X: numbered(o, memory, 6, size), o.segment = in_effect(s, seg_ds); break;
    case m_Y: numbered(o, memory, 7, size), o.segment = seg_es; break;           // never overridden: SDM p. 1854
    case m_A: o.kind = far_pointer, o.size = size, o.value = s64(s.in.number(size)); break;
    case m_S: numbered(o, segment_register, s.middle, 16); return s.middle < 6;
    case m_seg: numbered(o, segment_register, c.size, 16); break;
    case m_C: numbered(o, control_register, reg, size); return reg == 0 || (reg >= 2 && reg <= 4) || reg == 8;  // p. 1321
    case m_D: numbered(o, debug_register, reg, size); return reg < 8;                                         // p. 1324
    case m_P: numbered(o, mmx_register, s.middle, 64); break;
    case m_N: numbered(o, mmx_register, s.rm, 64); break;
    case m_V: numbered(o, xmm_register, reg, 128); break;
    case m_U: numbered(o, xmm_register, rm, 128); break;
    case m_xmm0: numbered(o, xmm_register, 0, 128); break;
    case m_st0: numbered(o, x87_register, 0, 80); break;
    case m_sti: numbered(o, x87_register, s.rm, 80); break;
    default: break;
    }
    return true;
}

void refuse(insn *out, u8 exception) {
    out->op = op_none;
    out->family = family_system;
    out->exception = exception;
    out->length = out->size = out->address_size = out->prefixes = out->count = 0;
    out->segment = no_segment;
    for (operand &o : out->operands)
        clear(o);
}

}  // namespace

void decode(const u8 *bytes, u32 available, mode m, insn *out) {
    state s;
    s.in = {bytes, available, 0, none};
    s.m = m;
    s.rex = s.repeat = 0;
    s.segment = no_segment;
    s.size_prefix = s.address_prefix = false;
    s.modrm = s.mod = s.middle = s.rm = 0;

    // Prefixes in any order (SDM p. 617); REX counts only right before the opcode (p. 624). Of two of one group the last
    // stands. In 64-bit mode ES, CS, SS and DS have no base, so an override by them leaves FS or GS in effect.
    bool lock = false;
    u8 opcode;
    for (;;) {
        opcode = s.in.byte();
        if (m == mode_64 && opcode >> 4 == 4) {
            s.rex = opcode;
            continue;
        }
        bool prefix = true;
        switch (opcode) {
        case 0x66: s.size_prefix = true; break;
        case 0x67: s.address_prefix = true; break;
        case 0xF0: lock = true; break;
        case 0xF2: case 0xF3: s.repeat = opcode; break;
        case 0x26: case 0x2E: case 0x36: case 0x3E:
            if (m == mode_32)
                s.segment = seg_es + (opcode - 0x26) / 8;
            break;
        case 0x64: case 0x65: s.segment = seg_fs + (opcode & 1); break;
        default: prefix = false; break;
        }
        if (!prefix)
            break;
        s.rex = 0;
    }

    const entry *map = one_byte;
    const index *of = &one_byte_lines;
    if (opcode == 0x0F) {
        opcode = s.in.byte();
        map = two_byte, of = &two_byte_lines;
        if (opcode == 0x38)
            opcode = s.in.byte(), map = three_38, of = &three_38_lines;
        else if (opcode == 0x3A)
            opcode = s.in.byte(), map = three_3A, of = &three_3A_lines;
    } else if (opcode >> 3 == 0xD8 >> 3)
        map = x87_map, of = &x87_lines;
    const lines l = of->of[opcode];
    if (l.modrm) {
        s.modrm = s.in.byte();
        s.mod = s.modrm >> 6, s.middle = s.modrm >> 3 & 7, s.rm = s.modrm & 7;
    }
    if (s.in.stop != none)
        return refuse(out, s.in.stop);

    const u8 column = s.repeat == 0xF3 ? pF3 : s.repeat == 0xF2 ? pF2 : s.size_prefix ? p66 : np;
    const entry *e = nullptr;
    for (u32 i = 0; i < l.count && !e; i++)
        if (fits(map[l.first + i], s, column))
            e = &map[l.first + i];
    if (!e)
        return refuse(out, invalid_opcode);

    // where 66 is a part of the opcode it sets no size; beside F2 it does (crc32: SDM p. 919)
    const bool half = s.size_prefix && e->column != p66;
    const bool wide = s.rex & 8, stack = m == mode_64 && e->flags & (d64 | f64);
    s.size = stack && e->flags & f64 ? 64 : wide ? 64 : half ? 16 : stack ? 64 : 32;
    if (e->flags & max32 && s.size == 64)
        s.size = 32;
    s.address_size = m == mode_64 ? s.address_prefix ? 32 : 64 : s.address_prefix ? 16 : 32;
    if (e->flags & no_mod)
        s.mod = 3;
    if (l.modrm && s.mod != 3)
        address(s);

    out->count = 0;
    bool exists = true;
    for (u32 i = 0; i < 4; i++) {
        operand &o = out->operands[i];
        if (i < 3 && e->operands[i].how != m_none) {
            exists = fill(s, e->operands[i], opcode, o) && exists;
            out->count++;
        } else
            clear(o);
    }
    if (s.in.stop != none)
        return refuse(out, s.in.stop);
    if (!exists || (lock && !(e->flags & lockable && out->operands[0].kind == memory)))    // SDM p. 1269
        return refuse(out, invalid_opcode);

    const u16 size = s.size;
    const code first = e->operands[0], second = e->operands[1];
    out->op = e->op + (e->flags & by_size ? size == 16 ? 0 : size == 32 ? 1 : 2 : 0) + (e->flags & by_w && wide ? 1 : 0) +
              (e->flags & by_address ? s.address_size == 16 ? 0 : s.address_size == 32 ? 1 : 2 : 0);
    out->family = lock ? u8{family_atomics} : e->family;
    out->exception = e->family == family_system ? general_protection : none;
    out->length = s.in.at;
    // an instruction on bytes: its first operand is one, or it is out from AL
    const bool byte = e->flags & of_byte || (first.size == w_b && first.how != m_I && first.how != m_Is && first.how != m_J && first.how != m_RM &&
                       first.how != m_seg) || (second.how == m_acc && second.size == w_b);
    out->size = byte ? 8 : size;
    out->address_size = s.address_size;
    out->prefixes = (lock ? prefix_lock : 0) |
                    (e->flags & repeats && s.repeat ? s.repeat == 0xF3 ? prefix_rep : prefix_repne : 0);
    out->segment = s.segment;
}

}  // namespace p18
