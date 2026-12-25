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
const area *area_at(u64 address);                     // null where nothing is; as all of these, with the lock held
void note_area(u64 from, u64 to, u64 rights, bool shared);

// threads.cpp: the guest's threads, each one of the system's, and what each has of the engine. Before the state lies its
// host stack, whose beginning is state::scratch[0]. scratch[1]: not 0 when p18_run is to begin with one instruction alone.
struct thread {
    state guest;                                      // first, so that a pointer to it is one to the thread
    thread *next;
    u32 number;                                       // as the system numbers it
    u32 away;                                         // not 0: it runs no code of the guest's and touches nothing that threads share
    bool leaves;                                      // its host stack may have frames of regions that are gone
    bool behind, hidden;                              // it has yet to pass the lock; its poll page cannot be read
    u32 started;                                      // the thread it makes has begun
    u64 memory, size;                                 // its own, with all of this
    u64 writes_from, writes_to;                       // where the system writes for it now
    u64 stale_fault, stale_age;                       // the last fault that found nothing to do, and rights_age then
    u32 tries;                                        // of a store that is part of a locked instruction
    u64 stack_at, stack_flags, stack_size;            // sigaltstack
    bool faults_blocked;                              // the guest has blocked SIGSEGV
    u64 robust;                                       // the guest's address of its list of robust locks, or 0
    u64 clear_number, tell[2];                        // where the guest wants its number: made 0 at its end, written when it begins
    u64 vectors[64][2];
    const u8 *vector_values;
    lookup_entry table[lookup_entries];
};
inline thread &current() { return *static_cast<thread *>(system_own()); }
thread *new_thread(u64 stack, u64 host_page);         // with its table empty and its poll page there; null: no memory
extern thread *threads;                               // all of them; the lock keeps the list
extern bool several;                                  // there has been a second one. Before, nothing below does anything

// One lock for all that threads share: the list of areas, the pages with code, the regions, the JIT. It is not held over an
// access that may fault. After it was taken the thread may have to leave (thread::leaves) before it goes on in a region.
void lock();
void unlock();
struct held {
    held() { lock(); }
    ~held() { unlock(); }
};
// Around whatever may wait: others then need not wait for this thread.
void go_away();
void come_back();
s64 waiting_call(u64 number, const u64 (&argument)[6]);        // a system call between the two
// With the lock held: as long as this lives no other thread runs code of the guest's, and each drops its host stack before it
// does so again.
class others_stopped {
public:
    others_stopped();
    ~others_stopped();

private:
    bool mine;
};
extern u32 stopping;                                  // not 0: that is wanted
extern u64 stops;
void ask_others();                                    // with the lock held: each other thread is to pass it soon; all_passed() is called then
bool others_asked();
s64 process_call(state *, u64 number, u64 (&argument)[6]);     // fork, vfork, clone, and what a thread tells of itself
s64 futex(u64 (&argument)[6]);
[[noreturn]] void end_thread(u64 status);
[[noreturn]] void end_program(u64 status);

// code.cpp: the regions, and what becomes of them when the guest's code changes. All but going_to_write and on_fault are
// called with the lock held.
void start_code(u64 host_page, bool jit_alone);
region code_at(state *, u64 address, bool one_instruction);    // takes the lock; null: the stack has to be dropped first
void code_changes(u64 from, u64 to);                  // before the guest's bytes there are written or go
void rights_changed(u64 from, u64 to);                // after the host has given the guest's rights to them
void going_to_write(u64 at, u64 bytes);               // before the host's system writes there: it would be refused
void never_guard(u64 at);                             // the system may write there at any time from now on
void all_passed();
void more_threads(bool);                              // from now on there may be several, or one alone
extern u64 rights_age;                                // goes up when the host's rights to any page change
bool on_fault(system_fault &);
void report_code();

// The parts of a system call. `argument`: its six arguments. Each gives RAX: the result, or an error's number, negative.
s64 memory_call(u64 number, u64 (&argument)[6]);      // brk, mmap, munmap, mprotect, mremap (memory.cpp)
s64 signal_call(u64 number, u64 (&argument)[6]);      // rt_sigaction, rt_sigprocmask, sigaltstack, rt_sigsuspend, pause (signals.cpp)
constexpr u64 stack_disabled = 2;                     // thread::stack_flags: asm-generic/signal-defs.h, SS_DISABLE
void start_faults(const fault_setting &);
s64 with_guest_faults(s64 (*start_program)(u64 (&)[6]), u64 (&argument)[6]);
bool guest_fault(const system_fault &);               // a fault that the guest itself made, or was sent. False: it ends the program
void start_memory(u64 host_page, u64 program_end);    // where brk begins, and the size of the host's pages

[[noreturn]] void refuse(const char *what);           // ends the program: it asks for `what`, which the runtime does not have

}  // namespace p18
