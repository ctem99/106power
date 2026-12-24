// The runtime on Linux for ppc64, big-endian (ELFv1) and little-endian (ELFv2): the first instructions of the program, and
// system.h by Linux's system calls. Numbers: Linux arch/powerpc/kernel/syscalls/syscall.tbl. The sources named here are
// those of commit ca20d5a011d3.
#include "system.h"

namespace p18 {

enum call : u64 {
    call_exit = 1, call_read = 3, call_write = 4, call_open = 5, call_close = 6, call_mmap = 90, call_mprotect = 125,
    call_sched_getaffinity = 223, call_exit_group = 234, call_getcpu = 302,
};

// asm-generic/mman-common.h, but for strong and no_reserve, which are powerpc's own (arch/powerpc/include/uapi/asm/mman.h:14, 17)
enum protection : u64 { readable = 1, writable = 2, strong_access = 0x10 };
enum mapping : u64 { map_private = 2, map_anonymous = 0x20, map_no_reserve = 0x40, map_fixed_no_replace = 0x100000 };

// "cr0.SO is the error condition, and r3 is the return value", the error number when it is set
// (Documentation/arch/powerpc/syscall64-abi.rst:35). The numbers of errors are x86's but for one: EDEADLOCK is 58
// (arch/powerpc/include/uapi/asm/errno.h:9), which x86 has as EDEADLK, 35.
static s64 ask_linux(call number, u64 a = 0, u64 b = 0, u64 c = 0, u64 d = 0, u64 e = 0, u64 f = 0) {
    register u64 r0 asm("r0") = number;
    register u64 r3 asm("r3") = a;
    register u64 r4 asm("r4") = b;
    register u64 r5 asm("r5") = c;
    register u64 r6 asm("r6") = d;
    register u64 r7 asm("r7") = e;
    register u64 r8 asm("r8") = f;
    asm volatile("sc\n\tbns+ 0,1f\n\tneg 3,3\n1:"
                 : "+r"(r0), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7), "+r"(r8)
                 : : "r9", "r10", "r11", "r12", "cr0", "ctr", "xer", "memory");
    return s64(r3) == -58 ? -35 : s64(r3);
}

static u64 rights(bool write, bool strong) { return readable | (write ? writable : 0) | (strong ? strong_access : 0); }

bool system_map(u64 at, u64 size, bool lazy, bool strong) {
    // a kernel that does not know map_fixed_no_replace takes the address for a wish
    s64 r = ask_linux(call_mmap, at, size, rights(true, strong), map_private | map_anonymous | map_fixed_no_replace | (lazy ? map_no_reserve : 0), u64(-1), 0);
    return u64(r) == at;
}

u64 system_memory(u64 size) {
    s64 r = ask_linux(call_mmap, 0, size, rights(true, false), map_private | map_anonymous, u64(-1), 0);
    return r > 0 ? u64(r) : 0;
}

bool system_protect(u64 at, u64 size, bool write, bool strong) { return ask_linux(call_mprotect, at, size, rights(write, strong)) == 0; }

s64 system_write(u64 file, u64 at, u64 count) { return ask_linux(call_write, file, at, count); }

void system_exit_thread(u64 status) {
    ask_linux(call_exit, status);
    __builtin_trap();
}

void system_exit(u64 status) {
    ask_linux(call_exit_group, status);
    __builtin_trap();
}

// The threads of the host this program may run on, counted from 0. A core's are those that Linux names as siblings, a mask
// in hexadecimal: 00000000,000000ff.
extern "C" void p18_host_threads(host_threads *h) {
    static u64 allowed[1024 / 64], all, per_core;
    if (!all) {
        s64 bytes = ask_linux(call_sched_getaffinity, 0, sizeof allowed, reinterpret_cast<u64>(allowed));
        for (s64 k = 0; k < bytes / 8; k++)
            all += u64(__builtin_popcountll(allowed[k]));
        static const char name[] = "/sys/devices/system/cpu/cpu0/topology/thread_siblings";
        char mask[512];
        u64 siblings = 0;
        if (s64 file = ask_linux(call_open, reinterpret_cast<u64>(name)); file >= 0) {
            s64 read = ask_linux(call_read, u64(file), reinterpret_cast<u64>(mask), sizeof mask);
            ask_linux(call_close, u64(file));
            for (s64 k = 0; k < read; k++) {
                u32 digit = u32(mask[k] - '0') < 10 ? u32(mask[k] - '0') : u32(mask[k] - 'a') < 6 ? u32(mask[k] - 'a' + 10) : 0;
                siblings += u64(__builtin_popcount(digit));
            }
        }
        all = all ? all : 1;
        for (per_core = 1; per_core * 2 <= siblings && per_core * 2 <= all;)
            per_core *= 2;
    }
    u32 here = 0;
    ask_linux(call_getcpu, reinterpret_cast<u64>(&here));
    u64 number = 0;
    for (u32 k = 0; k < here && k < 1024; k++)
        number += allowed[k / 64] >> k % 64 & 1;
    *h = {number, all, per_core};
}

// linux/auxvec.h
enum given : u64 {
    given_page = 6, given_user = 11, given_effective_user = 12, given_group = 13, given_effective_group = 14,
    given_clock_ticks = 17, given_secure = 23, given_random = 25, given_path = 31,
};

// `stack`: the count, the arguments, 0, the variables, 0, and the pairs of the auxiliary vector.
extern "C" [[noreturn, gnu::used]] void p18_linux_start(const u64 *stack) {
    start_values v{};
    v.arguments = *stack++;
    v.argument = reinterpret_cast<const u8 *const *>(stack);
    stack += v.arguments + 1;
    v.variable = reinterpret_cast<const u8 *const *>(stack);
    while (*stack++)
        v.variables++;
    for (; stack[0]; stack += 2)
        switch (stack[0]) {
        case given_page: v.page = stack[1]; break;
        case given_user: v.user = stack[1]; break;
        case given_effective_user: v.effective_user = stack[1]; break;
        case given_group: v.group = stack[1]; break;
        case given_effective_group: v.effective_group = stack[1]; break;
        case given_clock_ticks: v.clock_ticks = stack[1]; break;
        case given_secure: v.secure = stack[1]; break;
        case given_random: v.random = reinterpret_cast<const u8 *>(stack[1]); break;
        case given_path: v.path = reinterpret_cast<const u8 *>(stack[1]); break;
        }
    start(v);
}

}  // namespace p18

// Linux enters with r1 at the count. ELFv1: the entry is a function descriptor, from which Linux takes r2; ELFv2: r2 is the
// program's to make (arch/powerpc/kernel/process.c:1910-1943).
#if _CALL_ELF == 2
asm(R"(
	.text
	.balign 16
	.globl _start
	.type _start,@function
_start:
	bcl 20,31,1f
1:	mflr 2
	addis 2,2,.TOC.-1b@ha
	addi 2,2,.TOC.-1b@l
)"
#else
asm(R"(
	.section .opd,"aw",@progbits
	.balign 8
	.globl _start
_start:
	.quad .Lp18_start,.TOC.@tocbase,0
	.text
	.balign 16
.Lp18_start:
)"
#endif
R"(	mr 3,1
	li 0,0
	stdu 0,-128(1)
	mtlr 0
	bl p18_linux_start
	nop
	trap
)");
