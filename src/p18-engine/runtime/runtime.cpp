// The start of a translated program, the way from region to region, and what ends the program when the engine cannot go on.
#include "runtime.h"

#include "../order.h"
#include "../routines/routine.h"
#include "../routines/sse_fp.h"

namespace p18 {

extern "C" {
void p18_mxcsr_enter(const state *);                  // the runtime's own copies of the routines
void p18_cpuid(state *);

u32 p18_across = 0;                                   // the lock of accesses across a line (routines/locked.cpp)
}

// What a guest thread has of the engine's; the host's stack lies before it. state::scratch[0]: where that stack begins. [1]: not
// 0 when p18_run is to begin with one instruction alone.
struct thread {
    state guest;
    lookup_entry table[lookup_entries];
};
constexpr u64 host_stack = 8 << 20, host_stack_reserve = 64 << 10;     // the reserve is for the runtime and the routines
constexpr u64 guest_stack = 8 << 20;

guest_program program;
const kept_entry *kept_entries;
u64 kept_end, kept_fault_count;
const kept_fault *kept_faults;
const u8 *kept_values;

static bool strong_order() { return program.order == u64(order::sao); }

// messages

message &message::operator<<(const char *text) {
    while (*text && length < sizeof line - 1)
        line[length++] = *text++;
    return *this;
}

message &message::operator<<(u64 number) {
    char digits[21];
    u32 at = sizeof digits - 1;
    digits[at] = 0;
    do
        digits[--at] = char('0' + number % 10);
    while (number /= 10);
    return *this << digits + at;
}

message &message::operator<<(hex number) {
    char digits[19];
    u32 at = sizeof digits - 1;
    digits[at] = 0;
    do
        digits[--at] = "0123456789abcdef"[number.value & 15];
    while (number.value >>= 4);
    digits[--at] = 'x';
    digits[--at] = '0';
    return *this << digits + at;
}

void message::write(u64 file) const {
    message whole = *this;
    whole.line[whole.length++] = '\n';
    system_write(file, reinterpret_cast<u64>(whole.line), whole.length);
}

void message::end() const {
    write(2);
    system_exit(ended_by_engine);
}

message say() {
    message m;
    m << "p18: ";
    return m;
}

// from region to region

extern "C" {

[[noreturn, gnu::used, gnu::noinline]] void p18_run(state *s, u64 at) {
    const lookup_entry *table = reinterpret_cast<const lookup_entry *>(s->lookup);
    drop_stack_soon = false;                          // the host's stack is empty
    if (s->scratch[1]) {
        s->scratch[1] = 0;
        at = region_at(s, at, true)(s);
    }
    for (;;) {
        const lookup_entry &e = table[at % lookup_entries];
        region code = e.address == at ? e.code : p18_find(s, at);
        at = code(s);
    }
}

// 128 bytes: a frame with the areas the ABIs want a caller to have (112 bytes in ELFv1).
void p18_drop_stack(state *s, u64 address) {
    register u64 r3 asm("r3") = reinterpret_cast<u64>(s);
    register u64 r4 asm("r4") = address;
    register u64 r5 asm("r5") = s->scratch[0] - 128;
    asm volatile("li 0,0\n\tstd 0,0(5)\n\tmr 1,5\n\tbl p18_run\n\tnop" : : "r"(r3), "r"(r4), "r"(r5) : "r0", "memory");
    __builtin_unreachable();
}

u64 p18_trap(state *s, u64 vector, u64 error) {
    (say() << "the instruction at " << hex{s->rip} << " raises exception " << vector << " with error code " << hex{error}).end();
}

u64 p18_untranslated(state *s) {
    (say() << "the instruction at " << hex{s->rip} << " is one the engine does not do").end();
}

// for the compiler

void *memcpy(void *to, const void *from, unsigned long count) {
    u8 *t = static_cast<u8 *>(to);
    const u8 *f = static_cast<const u8 *>(from);
    for (; count >= 8; count -= 8, t += 8, f += 8)
        *reinterpret_cast<u64 *>(t) = *reinterpret_cast<const u64 *>(f);
    while (count--)
        *t++ = *f++;
    return to;
}

void *memset(void *to, int value, unsigned long count) {
    u8 *t = static_cast<u8 *>(to);
    while (count--)
        *t++ = u8(value);
    return to;
}

}  // extern "C"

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

static void map_program(u64 page) {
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
        memcpy(reinterpret_cast<void *>(g.address), g.bytes, g.filled);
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
        memcpy(reinterpret_cast<void *>(top), from, count);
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
// the platform's name, the random bytes, then the auxiliary vector, the pointers and the count. Returns RSP.
static u64 make_stack(const start_values &v, u64 features) {
    static const u8 platform[] = "x86_64", nothing[16] = {};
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
    const u64 name = s.bytes(platform, sizeof platform);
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
        {at_hwcap2, 0},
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
            memcpy(reinterpret_cast<void *>(at), text[k], length(text[k]));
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

// The value of an environment variable, null when there is none.
static const u8 *variable(const start_values &v, const char *name) {
    for (u64 k = 0; k < v.variables; k++) {
        u64 n = 0;
        while (name[n] && v.variable[k][n] == u8(name[n]))
            n++;
        if (!name[n] && v.variable[k][n] == '=')
            return v.variable[k] + n + 1;
    }
    return nullptr;
}

// Two variables are the engine's, unless the program has the rights of another user: P18_ENGINE=jit has the JIT make all code, also
// where the translator has made some. P18_REPORT names a file that gets a line with what the JIT did when the program ends.
void start(const start_values &given) {
    start_values v = given;
    bool jit_alone = false;
    if (!v.secure) {
        report_file = variable(v, "P18_REPORT");
        if (const u8 *engine = variable(v, "P18_ENGINE")) {
            jit_alone = engine[0] == 'j' && engine[1] == 'i' && engine[2] == 't' && !engine[3];
            if (!jit_alone && engine[0])
                (say() << "P18_ENGINE is jit or nothing, not " << reinterpret_cast<const char *>(engine)).end();
        }
    }
    if (&p18_program)
        program = p18_program;
    else
        open_kept(v);
    map_program(v.page);
    close_input();
    const guest_segment &last = program.segment[program.segments - 1];
    start_memory(v.page, last.address + last.size);
    const u64 size = host_stack + sizeof(thread), at = system_memory(size), poll_page = system_memory(v.page);
    if (!at || !poll_page)
        (say() << "no memory for a thread, " << size << " bytes").end();
    thread &t = *reinterpret_cast<thread *>(at + host_stack);
    t.table[0].address = 1;                           // an empty entry has an address of another place
    state &s = t.guest;
    s.lookup = reinterpret_cast<u64>(t.table);
    s.poll_page = poll_page;
    s.scratch[0] = at + host_stack;
    s.host_stack_limit = at + host_stack_reserve;
    s.alone = 1;                                      // until it maps what others may write (syscalls.cpp)

    s.gpr[0] = 1;                                     // AT_HWCAP is EDX of cpuid's leaf 1 (Linux arch/x86/include/asm/elf.h:240)
    p18_cpuid(&s);
    const u64 features = u32(s.gpr[2]);
    for (u64 &r : s.gpr)                              // Linux clears them (elf.h:104)
        r = 0;
    s.gpr[4] = make_stack(v, features);

    s.selector[seg_cs] = 0x33;                        // as Linux has them for a program of 64 bits
    s.selector[seg_ss] = 0x2B;
    s.other_flags = 0x202;                            // IF and the bit that is always 1 (Linux arch/x86/kernel/process_64.c:578)
    s.mxcsr = mxcsr_ordinary;                         // 1F80H, what the processor starts with, and so does x87's 037FH
    s.x87_control = 0x37F;
    p18_mxcsr_enter(&s);
    start_code(&s, v.page, jit_alone);
    p18_drop_stack(&s, program.entry);
}

}  // namespace p18
