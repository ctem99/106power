// The JIT in the bench. It makes its code in the POWER8 program itself (runtime.cpp); here the same code is made once more, for
// what the bench tells of each code of STEM.codes and, as text for the assembler, for a look at it.
#include "listing.h"

#include <cstdio>
#include <vector>

#include "../jit/jit.h"

namespace p18 {

namespace {

struct guest_code {
    const u8 *bytes;
    u32 length;
    u64 address;
};

const u8 *read(void *context, u64 at, u32 *available) {
    const guest_code &g = *static_cast<const guest_code *>(context);
    if (at - g.address >= g.length)
        return nullptr;
    *available = u32(g.address + g.length - at);
    return g.bytes + (at - g.address);
}

// The routine that a place of the code shared by all regions stands for; "seldom" is the whole instruction's too, for the rare
// cases of one that the region has code for.
const char *name_of(const jit &j, u32 at) {
    const auto &p = j.at;
    return at == p.trap ? "p18_trap" : at == p.untranslated ? "p18_untranslated" : at == p.flags || at == p.carry ? "p18_flags" :
           at == p.update ? "p18_update" : at == p.string ? "p18_jit_string" : at == p.divide ? "p18_divide" :
           at == p.whole || at == p.instruction ? "p18_jit_instruction" : at == p.seldom ? "seldom" :
           at == p.drop ? "p18_drop_stack" : "p18_find";
}

}  // namespace

std::string jit_listing(const std::string &name, const u8 *bytes, u32 length, u64 address, bool one, const options &opt, std::string &text) {
    constexpr u64 area_bytes = 1 << 20;
    static std::vector<u8> memory(2 * area_bytes);
    u8 *const area = memory.data() + (-reinterpret_cast<uintptr_t>(memory.data()) & (area_bytes - 1));
    static std::vector<u64> tables(1 << 17);
    static jit j;
    guest_code g{bytes, length, address};
    jit_options o;
    o.accesses = opt.order;
    o.little = opt.little;
    if (!jit_start(&j, o, {}, {area, area_bytes, tables.data(), tables.size() * 8}, {read, &g}))
        return "memory";
    std::string lacks;
    for (u32 at = 0; at < (one ? 1 : length); at++) {
        j.lacks = families;
        const u32 from = j.out.at;
        if (!jit_find(&j, address + at))
            return "room";
        if (at == 0 && j.lacks < families)
            lacks = family_name(j.lacks);
        text += "\t.section .text." + name + "_" + std::to_string(at) + ",\"ax\",@progbits\n";
        for (u32 n = from; n < j.out.at; n++) {
            const u32 word = j.out.base[n], to = n + u32(int(word << 6) >> 8);
            char line[64];
            if (word >> 26 == 18 && to < j.at.end)
                snprintf(line, sizeof line, "\t%s .%s\n", is_link(word) ? "bl" : "b", name_of(j, to));
            else
                snprintf(line, sizeof line, "\t.long 0x%08x\n", word);
            text += line;
        }
    }
    return lacks;
}

}  // namespace p18
