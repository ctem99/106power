// The system the runtime runs on, as the rest of the runtime sees it. linux.cpp is the only file that knows its calls,
// numbers and structures. Results are 0 or more, or Linux's error number for x86, negative.
#pragma once
#include "state.h"

namespace p18 {

// What the system gave this program at its start. The strings are bytes, ended by 0.
struct start_values {
    u64 arguments, variables;
    const u8 *const *argument, *const *variable;
    u64 page;                                         // the size of the host's pages
    u64 user, effective_user, group, effective_group, secure, clock_ticks;
    const u8 *random;                                 // 16 bytes, or 0
    const u8 *path;                                   // the file that was started, or 0
    u64 file;                                         // the program's file, opened by the system for the engine, or no_file
};

constexpr u64 no_file = ~u64{0};

[[noreturn]] void start(const start_values &);        // runtime.cpp; called once, by the system's file

// New memory at just this place, all 0, to be read and written. False when the place is taken or not to be had.
// lazy: memory is only reserved when it is used. strong: with x86's order of accesses (Strong Access Ordering).
bool system_map(u64 at, u64 size, bool lazy, bool strong);
u64 system_memory(u64 size);                          // the same, for the engine itself, at a place the system picks; 0: none
bool system_protect(u64 at, u64 size, bool write, bool strong);
bool system_hide(u64 at, u64 size, bool hidden);      // whether an access faults, or it can be read
bool system_run(u64 at, u64 size, bool write = false);                         // makes it memory to be read and run, by the host
u64 system_code_memory(u64 size);                     // to be read, written and run, at a multiple of its size, a power of 2; 0: none

// An access of this program's to memory that is not there or that it has no right to.
struct system_fault {
    bool sent;                                        // no access: somebody sent the signal
    u64 address;
    u64 pc, *registers;                               // the host's instruction and its 32 registers. It goes on with what is here then
};
// Has every fault handled by `handler`, which gives false when the program is to end as the system ends one. Returns what
// whoever started this program had set for that signal.
struct fault_setting { bool ignored, blocked; };
fault_setting system_catch_faults(bool (*handler)(system_fault &));

// What x86-64 Linux's system call `number` asks for, asked of this system. Numbers, flags, structures and results are those
// of x86-64 Linux, but what lies in memory is in the host's byte order. Signal handlers are the host's functions.
// strong_memory: a right for mmap and mprotect beside x86's, for memory with x86's order of accesses.
s64 system_call(u64 number, u64 a = 0, u64 b = 0, u64 c = 0, u64 d = 0, u64 e = 0, u64 f = 0);
constexpr u64 strong_memory = 0x10;

// The running thread's own pointer, in the register the ABI keeps for it; a handler of a fault finds the same.
inline void *system_own() {
    void *own;
    asm("mr %0,13" : "=r"(own));
    return own;
}
inline void system_set_own(void *own) { asm volatile("mr 13,%0" : : "r"(own)); }

// A thread of this program that begins in p18_thread_begin with its own pointer, on the stack below `stack`. `flags`: x86-64
// Linux's, for clone. Its number is written to *number, as the host's, before it runs; `clear`: where the guest wants a 0 and
// a wake at its end, or 0. Gives the number.
s64 system_start_thread(u64 flags, u64 stack, void *own, u32 *number, u64 clear);
extern "C" [[noreturn]] void p18_thread_begin(void *own);

// Waits while *at is `value`, or for less; wakes up to `count` that wait there. Of threads of this program.
void system_wait(u32 *at, u32 value);
void system_wake(u32 *at, u32 count);

s64 system_write(u64 file, u64 at, u64 count);
[[noreturn]] void system_exit_thread(u64 status, u64 at = 0, u64 size = 0);    // gives back that memory, its own stack, first
[[noreturn]] void system_exit(u64 status);

}  // namespace p18
