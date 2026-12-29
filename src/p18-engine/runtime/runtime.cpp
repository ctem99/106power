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

constexpr u64 first_stack = 8 << 20;                   // of the first thread, on the host

const kept_entry *kept_entries;
u64 kept_end, kept_fault_count;
const kept_fault *kept_faults;
const u8 *kept_values;

// from region to region

extern "C" {

// Here the host's stack has no frames of regions.
[[noreturn, gnu::used, gnu::noinline]] void p18_run(state *s, u64 at) {
    thread &t = *reinterpret_cast<thread *>(s);
    for (;;) {
        if (__atomic_load_n(&stopping, __ATOMIC_RELAXED)) {
            lock();
            unlock();
        }
        region code = nullptr;
        if (s->scratch[1]) {
            code = code_at(s, at, true);
            s->scratch[1] = code == nullptr;
        } else if (const lookup_entry &e = t.table[at % lookup_entries]; e.address == at) {
            code = e.code;
        } else {
            code = code_at(s, at, false);
        }
        t.leaves = false;
        if (code)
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

}  // extern "C"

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
    thread *const t = new_thread(first_stack, v.page);
    if (!t)
        (say() << "no memory for the first thread, " << first_stack + sizeof(thread) << " bytes").end();
    system_set_own(t);
    threads = t;
    t->number = u32(system_call(linux_gettid));
    state &s = t->guest;
    s.alone = 1;                                      // until there is a second thread, or it maps what others may write (syscalls.cpp)

    s.gpr[0] = 1;                                     // AT_HWCAP is EDX of cpuid's leaf 1 (Linux arch/x86/include/asm/elf.h:240)
    p18_cpuid(&s);
    const u64 features = u32(s.gpr[2]);
    for (u64 &r : s.gpr)                              // Linux clears them (elf.h:104)
        r = 0;
    s.gpr[4] = make_stack(v, "x86_64", features, 0);

    s.selector[seg_cs] = 0x33;                        // as Linux has them for a program of 64 bits
    s.selector[seg_ss] = 0x2B;
    s.other_flags = 0x202;                            // IF and the bit that is always 1 (Linux arch/x86/kernel/process_64.c:578)
    s.mxcsr = mxcsr_ordinary;                         // 1F80H, what the processor starts with, and so does x87's 037FH
    s.x87_control = 0x37F;
    p18_mxcsr_enter(&s);
    start_code(v.page, jit_alone);
    p18_drop_stack(&s, program.entry);
}

}  // namespace p18
