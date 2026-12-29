// The guest's program in memory and the stack it starts with, as Linux makes both. For the runtime of every guest that has pages of
// 4096 bytes and 64 bits.
#include "image.h"

#include "../order.h"
#include "../routines/routine.h"
#include "message.h"

namespace p18 {

constexpr u64 guest_stack = 8 << 20;

guest_program program;

static bool strong_order() { return program.order == u64(order::sao); }

// the guest's memory

// Rights are kept by pages: where one has parts of several segments it gets what any of them needs. 0: no segment is there.
static u64 rights_of(u64 at, u64 page) {
    u64 rights = 0;
    for (u64 k = 0; k < program.segments; k++) {
        const guest_segment &g = program.segment[k];
        if (g.address < at + page && at < g.address + g.size)
            rights |= may_read | (g.rights & guest_write ? may_write : 0) | (g.rights & guest_run ? may_run : 0);
    }
    return rights;
}

void map_program(u64 page) {
    u64 mapped = 0;
    for (u64 k = 0; k < program.segments; k++) {
        const guest_segment &g = program.segment[k];
        u64 from = g.address & -page, to = (g.address + g.size + page - 1) & -page;
        if (from < mapped)
            from = mapped;
        if (from < to) {
            if (!system_map(from, to - from, false, strong_order()))
                (say() << "the program's memory at " << hex{from} << ", " << to - from << " bytes, is not to be had").end();
            mapped = to;
        }
        __builtin_memcpy(reinterpret_cast<void *>(g.address), g.bytes, g.filled);
    }
    for (u64 k = 0, done = 0; k < program.segments; k++) {
        const guest_segment &g = program.segment[k];
        u64 at = g.address & -page, end = (g.address + g.size + page - 1) & -page;
        for (at = at < done ? done : at; at < end; at = done) {
            const bool write = rights_of(at, page) & may_write;
            for (done = at + page; done < end && bool(rights_of(done, page) & may_write) == write;)
                done += page;
            if (!write && !system_protect(at, done - at, false, strong_order()))
                (say() << "the program's memory at " << hex{at} << " cannot be protected").end();
        }
        for (at = g.address & -guest_page; at < g.address + g.size; at += guest_page)
            note_area(at, at + guest_page, rights_of(at, guest_page), false);
    }
}

// the guest's stack

// Writes downwards from the end of the stack.
struct stack {
    u64 top;

    u64 bytes(const u8 *from, u64 count) {
        top -= count;
        __builtin_memcpy(reinterpret_cast<void *>(top), from, count);
        return top;
    }
    void word(u64 n, u64 value) { reinterpret_cast<u64 *>(top)[n] = turned(value); }
};

static u64 length(const u8 *text) {                   // with the 0 that ends it
    u64 n = 0;
    while (text[n++]) {}
    return n;
}

// Whether the program header PT_GNU_STACK asks for a stack with code. Without one an x86-64 program gets none (Linux
// arch/x86/include/asm/elf.h, the table before elf_read_implies_exec, "exec-none").
static bool stack_runs() {
    for (u64 k = 0; program.headers && k < program.header_count; k++) {
        const u32 *header = reinterpret_cast<const u32 *>(program.headers + k * program.header_size);
        if (turned(header[0]) == 0x6474E551)          // elf.h: p_type, then p_flags, of which bit 0 is "execute"
            return turned(header[1]) & 1;
    }
    return false;
}

// Types of the auxiliary vector: linux/auxvec.h of linux-libc-dev 6.12.38. The order below is that of Linux
// (fs/binfmt_elf.c:249-277). There is no vDSO, so there is no AT_SYSINFO_EHDR.
enum auxiliary : u64 {
    at_null = 0, at_phdr = 3, at_phent = 4, at_phnum = 5, at_pagesz = 6, at_base = 7, at_flags = 8, at_entry = 9, at_uid = 11,
    at_euid = 12, at_gid = 13, at_egid = 14, at_platform = 15, at_hwcap = 16, at_clktck = 17, at_secure = 23, at_random = 25,
    at_hwcap2 = 26, at_execfn = 31,
};

// The stack as Linux leaves it for a program (fs/binfmt_elf.c:192-355): from the top the path, the variables, the arguments,
// the platform's name, the random bytes, then the auxiliary vector, the pointers and the count. Returns the stack pointer.
u64 make_stack(const start_values &v, const char *platform, u64 features, u64 more_features) {
    static const u8 nothing[16] = {};
    const u8 *path = v.path ? v.path : nothing;
    u64 texts = length(path);
    for (u64 k = 0; k < v.arguments; k++)
        texts += length(v.argument[k]) + 8;
    for (u64 k = 0; k < v.variables; k++)
        texts += length(v.variable[k]) + 8;
    u64 size = (guest_stack + texts + v.page - 1) & -v.page;
    if (guest_end - size < guest_program_end || !system_map(guest_end - size, size, true, strong_order()))
        (say() << "the guest's stack, " << size << " bytes below " << hex{guest_end} << ", is not to be had").end();
    note_area(guest_end - size, guest_end, may_read | may_write | (stack_runs() ? u64(may_run) : 0), false);

    stack s{guest_end - 8};
    path = reinterpret_cast<const u8 *>(s.bytes(path, length(path)));
    // the texts of the arguments lie in their order, before those of the variables
    u64 variables_end = s.top;
    for (u64 k = 0; k < v.variables; k++)
        s.top -= length(v.variable[k]);
    u64 arguments_end = s.top;
    for (u64 k = 0; k < v.arguments; k++)
        s.top -= length(v.argument[k]);
    const u64 arguments_at = s.top;
    const u64 name = s.bytes(reinterpret_cast<const u8 *>(platform), length(reinterpret_cast<const u8 *>(platform)));
    const u64 random = s.bytes(v.random ? v.random : nothing, 16);

    const u64 pairs[][2] = {
        {at_hwcap, features},
        {at_pagesz, guest_page},
        {at_clktck, v.clock_ticks},
        {at_phdr, program.headers},
        {at_phent, program.header_size},
        {at_phnum, program.header_count},
        {at_base, 0},                                 // no interpreter
        {at_flags, 0},
        {at_entry, program.entry},
        {at_uid, v.user},
        {at_euid, v.effective_user},
        {at_gid, v.group},
        {at_egid, v.effective_group},
        {at_secure, v.secure},
        {at_random, random},
        {at_hwcap2, more_features},
        {at_execfn, reinterpret_cast<u64>(path)},
        {at_platform, name},
        {at_null, 0},
    };
    constexpr u64 vector = 2 * (sizeof pairs / sizeof *pairs);
    s.top = (s.top & -16) - 8 * vector;
    s.top = (s.top - 8 * (1 + v.arguments + 1 + v.variables + 1)) & -16;
    u64 n = 0;
    s.word(n++, v.arguments);
    auto texts_at = [&](u64 at, u64 end, u64 count, const u8 *const *text) {
        for (u64 k = 0; k < count; k++) {
            s.word(n++, at);
            __builtin_memcpy(reinterpret_cast<void *>(at), text[k], length(text[k]));
            at += length(text[k]);
        }
        if (at != end)
            (say() << "the arguments changed while they were copied").end();
        s.word(n++, 0);
    };
    texts_at(arguments_at, arguments_end, v.arguments, v.argument);
    texts_at(arguments_end, variables_end, v.variables, v.variable);
    for (const u64 (&pair)[2] : pairs) {
        s.word(n++, pair[0]);
        s.word(n++, pair[1]);
    }
    return s.top;
}

}  // namespace p18
