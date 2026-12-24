// What the files of the runtime share. The runtime is the part of a translated program that is not translated: it lays out
// the guest's memory and stack, goes from region to region, and does what the guest asks of its system. It has no C library
// and is built for a big-endian and for a little-endian host.
#pragma once
#include "../cache/format.h"
#include "calls.h"
#include "program.h"
#include "system.h"

namespace p18 {

constexpr u64 ended_by_engine = 125;                  // the exit status when the engine cannot go on

struct hex { u64 value; };

// A line of texts, numbers and hex{} numbers. say() begins one with "p18: ", end() writes it to the standard error and ends
// the program.
class message {
public:
    message &operator<<(const char *text);
    message &operator<<(u64 number);
    message &operator<<(hex number);
    const char *text() const { return line; }
    void write(u64 file) const;
    [[noreturn]] void end() const;

private:
    char line[2048] = {};
    u64 length = 0;
};
message say();

// The program that runs. That of a kept file has its regions in kept_entries, and region is null.
extern guest_program program;
extern const kept_entry *kept_entries;
extern u64 kept_end;                                  // the kept file lies from kept_base to here; 0: there is none
void open_kept(start_values &);                       // cache/open.cpp: makes them of the kept file the arguments ask for
void close_input();                                   // gives back the bytes the program's segments were copied from

u64 region_address(u64 number);                       // regions are numbered by address, from 0 to program.regions
u64 first_region(u64 address);                        // the number of the first one there or behind it

constexpr u64 guest_page = 4096;

// The parts of a system call. `argument`: its six arguments. Each gives RAX: the result, or an error's number, negative.
s64 memory_call(u64 number, u64 (&argument)[6]);      // brk, mmap, munmap, mprotect, mremap (memory.cpp)
s64 signal_call(u64 number, u64 (&argument)[6]);      // rt_sigaction, sigaltstack, rt_sigsuspend, pause (signals.cpp)
void start_memory(u64 host_page, u64 program_end);    // where brk begins, and the size of the host's pages

[[noreturn]] void refuse(const char *what);           // ends the program: it asks for `what`, which the runtime does not have

}  // namespace p18
