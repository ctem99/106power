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
};

[[noreturn]] void start(const start_values &);        // runtime.cpp; called once, by the system's file

// New memory at just this place, all 0, to be read and written. False when the place is taken or not to be had.
// lazy: memory is only reserved when it is used. strong: with x86's order of accesses (Strong Access Ordering).
bool system_map(u64 at, u64 size, bool lazy, bool strong);
u64 system_memory(u64 size);                          // the same, for the engine itself, at a place the system picks; 0: none
bool system_protect(u64 at, u64 size, bool write, bool strong);

s64 system_write(u64 file, u64 at, u64 count);
[[noreturn]] void system_exit_thread(u64 status);
[[noreturn]] void system_exit(u64 status);

}  // namespace p18
