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
extern const kept_fault *kept_faults;                 // its fault map
extern u64 kept_fault_count;
extern const u8 *kept_values;
void open_kept(start_values &);                       // cache/open.cpp: makes them of the kept file the arguments ask for
void close_input();                                   // gives back the bytes the program's segments were copied from

extern const u8 *report_file;                         // gets a line at the program's end (report_code), if there is one

constexpr u64 guest_page = 4096;

// memory.cpp: the guest's memory as the guest has it. Rights as x86's mprotect has them: asm-generic/mman-common.h.
enum : u64 { may_read = 1, may_write = 2, may_run = 4 };
struct area {
    u64 from, to, rights;
    bool shared;                                      // others may write it, or the program itself at another address
};
const area *area_at(u64 address);                     // null where nothing is
void note_area(u64 from, u64 to, u64 rights, bool shared);

// code.cpp: the regions, and what becomes of them when the guest's code changes.
void start_code(state *, u64 host_page, bool jit_alone);
region region_at(state *, u64 address, bool one_instruction = false);          // made now if there is none
void code_changes(u64 from, u64 to);                  // before the guest's bytes there are written or go
void rights_changed(u64 from, u64 to);                // after the host has given the guest's rights to them
void going_to_write(u64 at, u64 bytes);               // before the host's system writes there: it would be refused
extern bool drop_stack_soon;                          // the host's stack may have frames of regions that are gone
bool on_fault(system_fault &);
void report_code();

// The parts of a system call. `argument`: its six arguments. Each gives RAX: the result, or an error's number, negative.
s64 memory_call(u64 number, u64 (&argument)[6]);      // brk, mmap, munmap, mprotect, mremap (memory.cpp)
s64 signal_call(u64 number, u64 (&argument)[6]);      // rt_sigaction, rt_sigprocmask, sigaltstack, rt_sigsuspend, pause (signals.cpp)
void start_faults(const fault_setting &);
s64 with_guest_faults(s64 (*start_program)(u64 (&)[6]), u64 (&argument)[6]);
bool guest_fault(const system_fault &);               // a fault that the guest itself made, or was sent. False: it ends the program
void start_memory(u64 host_page, u64 program_end);    // where brk begins, and the size of the host's pages

[[noreturn]] void refuse(const char *what);           // ends the program: it asks for `what`, which the runtime does not have

}  // namespace p18
