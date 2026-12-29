// The runtime of a translated arm64 Linux program (../runtime/ has x86-64's): its start, the way from region to region, and what it
// asks of its system. One thread, no signal handlers, and no JIT: all code is translated before, and a program that goes where no
// region begins ends with the address. Those three, and the calls the C library needs, are the rows after "integer and memory
// instructions".
#include "../order.h"
#include "../routines/routine.h"
#include "../runtime/calls.h"
#include "../runtime/image.h"
#include "../runtime/message.h"
#include "exact.h"
#include "state.h"

namespace p18 {

extern "C" {
extern const guest_program p18_program;               // the translator's
u32 p18_across = 0;                                   // the lock of accesses across a line (routines/locked.cpp)
}

void note_area(u64, u64, u64, bool) {}                // nothing asks yet what lies where

namespace arm64 {

constexpr u64 first_stack = 8 << 20;                  // on the host

static lookup_entry table[lookup_entries];
static state guest;
static u64 heap, heap_end;                            // brk: what the program has, and up to where memory is mapped
static u64 host_page;

static region code_at(u64 address) {
    u64 low = 0, high = program.regions;
    while (low < high) {
        const u64 middle = (low + high) / 2;
        if (program.region[middle].address < address)
            low = middle + 1;
        else
            high = middle;
    }
    if (low == program.regions || program.region[low].address != address)
        (say() << "the program goes to " << hex{address} << ", where no translated code begins").end();
    table[address % lookup_entries] = program.region[low];
    return program.region[low].code;
}

extern "C" {

// Here the host's stack has no frames of regions.
[[noreturn, gnu::used, gnu::noinline]] void p18_run(p18::state *s, u64 at) {
    for (;;) {
        const lookup_entry &e = table[at % lookup_entries];
        at = (e.address == at ? e.code : code_at(at))(s);
    }
}

// 128 bytes: a frame with the areas the ABIs want a caller to have (112 bytes in ELFv1).
void p18_drop_stack(p18::state *s, u64 address) {
    register u64 r3 asm("r3") = reinterpret_cast<u64>(s);
    register u64 r4 asm("r4") = address;
    register u64 r5 asm("r5") = s->scratch[0] - 128;
    asm volatile("li 0,0\n\tstd 0,0(5)\n\tmr 1,5\n\tbl p18_run\n\tnop" : : "r"(r3), "r"(r4), "r"(r5) : "r0", "memory");
    __builtin_unreachable();
}

region p18_find(p18::state *, u64 address) { return code_at(address); }

u64 p18_arm64_trap(state *s, u64 what, u64 number) {
    static const char *const names[] = {"is no instruction", "is a breakpoint", "has an address that is not aligned",
                                        "raises an exception of floating point that traps"};
    (say() << "the instruction at " << hex{s->pc} << " " << names[what] << " (" << number << ")").end();
}

u64 p18_untranslated(p18::state *s) {
    (say() << "the instruction at " << hex{reinterpret_cast<state *>(s)->pc} << " is one the engine does not do").end();
}

void p18_arm64_code_changed(state *, u64) {}          // new code has no region anyway: code_at says so

}  // extern "C"

// Linux's error numbers, negative.
constexpr s64 no_memory = -12, wrong_argument = -22;

static s64 set_heap(u64 to) {                         // brk: the end that is, when it cannot be the one asked for
    if (to < program.segment[program.segments - 1].address || to >= guest_program_end)
        return s64(heap);
    const u64 end = (to + host_page - 1) & -host_page;
    if (end > heap_end) {
        if (!system_map(heap_end, end - heap_end, false, false))
            return s64(heap);
        heap_end = end;
    } else if (to < heap) {                           // Linux gives new memory, all 0, when the heap grows again
        for (u64 at = to; at < heap; at++)
            *reinterpret_cast<u8 *>(at) = 0;
    }
    return s64(heap = to);
}

// The system calls of arm64 Linux: asm-generic/unistd.h. system.h takes x86-64's numbers (../runtime/syscalls.inc) and gives the
// error numbers of both. What is here moves bytes only; a call with structures in memory is not one of these.
static s64 answer(state *s) {
    const u64 a[] = {s->x[0], s->x[1], s->x[2], s->x[3], s->x[4], s->x[5]};
    switch (s->x[8]) {
    case 63: return system_call(linux_read, a[0], a[1], a[2]);
    case 64: return system_call(linux_write, a[0], a[1], a[2]);
    case 93:
    case 94: system_exit(a[0] & 0xFF);
    case 172: return system_call(linux_getpid);
    case 178: return system_call(linux_gettid);
    case 214: return set_heap(a[0]);
    case 215: return system_call(linux_munmap, a[0], a[1]);
    case 222: {                                       // mmap: private, of no file, at a place the system picks
        if ((a[3] & 0x7F) != 0x22 || a[1] == 0)
            return wrong_argument;
        const s64 at = system_call(linux_mmap, 0, a[1], a[2] & 4 ? (a[2] & ~4ull) | may_read : a[2], a[3], ~u64{0}, 0);
        return at < 0 && at > -4096 ? no_memory : at;
    }
    case 226: return system_call(linux_mprotect, a[0], a[1], a[2] & 4 ? (a[2] & ~4ull) | may_read : a[2]);
    default:
        (say() << "the program asks for system call " << s->x[8] << ", which the engine does not have for arm64 yet").end();
    }
}

extern "C" u64 p18_arm64_syscall(state *s, u64) {     // svc with any number is Linux's
    s->x[0] = u64(answer(s));
    return s->pc;
}

}  // namespace arm64

// Where a thread of the program's would begin (system.h); no call that makes one is answered.
extern "C" void p18_thread_begin(void *) { (say() << "a thread began that nobody made").end(); }

// The features an arm64 Linux tells a program of the presented processor: AT_HWCAP and AT_HWCAP2 (asm/hwcap.h) as read on it.
constexpr u64 features = 0x2FB3FFFF, more_features = 0x181;

void start(const start_values &v) {
    using namespace arm64;
    program = p18_program;
    host_page = v.page;
    map_program(v.page);
    const guest_segment &last = program.segment[program.segments - 1];
    heap = heap_end = (last.address + last.size + v.page - 1) & -v.page;
    const u64 stack = system_memory(first_stack);
    if (!stack)
        (say() << "no memory for the first thread, " << first_stack << " bytes").end();
    guest.scratch[0] = stack + first_stack;
    guest.host_stack_limit = stack + 0x10000;
    guest.lookup = guest.poll_page = reinterpret_cast<u64>(table);
    guest.alone = 1;
    guest.x[31] = make_stack(v, "aarch64", features, more_features);
    table[0].address = 1;                             // no entry has an address of its own place
    p18_arm64_enter_floats(&guest);
    p18_drop_stack(reinterpret_cast<p18::state *>(&guest), program.entry);
}

}  // namespace p18
