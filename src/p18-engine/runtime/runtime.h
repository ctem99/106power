// What the files of the runtime share. The runtime is the part of a translated program that is not translated: it lays out
// the guest's memory and stack, goes from region to region, and does what the guest asks of its system. It has no C library
// and is built for a big-endian and for a little-endian host.
#pragma once
#include "calls.h"
#include "program.h"
#include "system.h"

namespace p18 {

constexpr u64 ended_by_engine = 125;                  // the exit status when the engine cannot go on

struct hex { u64 value; };

// Ends the program with "p18: " and the parts, which are texts, numbers and hex{} numbers, on the standard error.
class message {
public:
    message &operator<<(const char *text);
    message &operator<<(u64 number);
    message &operator<<(hex number);
    [[noreturn]] void end();

private:
    char line[256];
    u64 length = 0;
};

constexpr u64 guest_page = 4096;

// The parts of a system call. `argument`: its six arguments. Each gives RAX: the result, or an error's number, negative.
s64 memory_call(u64 number, u64 (&argument)[6]);      // brk, mmap, munmap, mprotect, mremap (memory.cpp)
s64 signal_call(u64 number, u64 (&argument)[6]);      // rt_sigaction, sigaltstack, rt_sigsuspend, pause (signals.cpp)
void start_memory(u64 host_page, u64 program_end);    // where brk begins, and the size of the host's pages

[[noreturn]] void refuse(const char *what);           // ends the program: it asks for `what`, which the runtime does not have

}  // namespace p18
