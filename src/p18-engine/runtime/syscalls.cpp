// The system calls of an x86-64 Linux program. The number is in EAX, the arguments in RDI, RSI, RDX, R10, R8 and R9, the
// result in RAX. The numbers are x86's own; system.h has what is asked of the host.
#include "runtime.h"

namespace p18 {

const char *call_name(u64 number) {
    switch (number) {
#define CALL(n, name) case n: return #name;
#include "syscalls.inc"
#undef CALL
    }
    return nullptr;
}

enum : u64 {
#define CALL(n, name) linux_##name = n,
#include "syscalls.inc"
#undef CALL
};
constexpr s64 no_such_call = -38;                     // ENOSYS

static s64 answer(state *s) {
    const u64 a = s->gpr[7], b = s->gpr[6], c = s->gpr[2];
    const u64 number = u32(s->gpr[0]);                // Linux arch/x86/entry/syscall_64.c:37, 59
    switch (number) {
    case linux_write: return system_write(u32(a), b, c);
    case linux_exit: system_exit_thread(a);
    case linux_exit_group: system_exit(a);
    }
    if (const char *name = call_name(number))
        (message() << "p18: the program asks for " << name << ", system call " << number << ", at " << hex{s->rip}
                   << ", which the runtime does not have").end();
    return no_such_call;
}

extern "C" u64 p18_syscall(state *s) {
    s->gpr[0] = u64(answer(s));
    return s->gpr[1];
}

// A selector into FS or GS. Linux's flat segments for programs, and none: their base is 0.
extern "C" u64 p18_trap(state *, u64 vector, u64 error);
extern "C" void p18_load_segment(state *s, u64 which, u64 selector) {
    if (selector > 3 && selector != 0x23 && selector != 0x2B && selector != 0x33)
        p18_trap(s, 13, selector & 0xFFFC);
    s->selector[which] = u16(selector);
    (which == seg_fs ? s->fs_base : s->gs_base) = 0;
}

}  // namespace p18
