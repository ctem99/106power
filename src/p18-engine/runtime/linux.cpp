// The runtime on Linux for ppc64, big-endian (ELFv1) and little-endian (ELFv2): the first instructions of the program, and
// system.h by Linux's system calls. Numbers: Linux arch/powerpc/kernel/syscalls/syscall.tbl. The sources named here are
// those of commit ca20d5a011d3.
#include "calls.h"
#include "system.h"

namespace p18 {

enum call : u64 {
    call_exit = 1, call_read = 3, call_write = 4, call_open = 5, call_close = 6, call_mmap = 90, call_munmap = 91,
    call_mprotect = 125, call_futex = 221, call_sched_getaffinity = 223, call_exit_group = 234, call_getcpu = 302,
};

// asm-generic/mman-common.h, but for strong and no_reserve, which are powerpc's own (arch/powerpc/include/uapi/asm/mman.h:14, 17)
enum protection : u64 { readable = 1, writable = 2, runnable = 4, strong_access = 0x10 };
enum mapping : u64 { map_private = 2, map_anonymous = 0x20, map_no_reserve = 0x40, map_fixed_no_replace = 0x100000 };

// "cr0.SO is the error condition, and r3 is the return value", the error number when it is set
// (Documentation/arch/powerpc/syscall64-abi.rst:35). The numbers of errors are x86's but for one: EDEADLOCK is 58
// (arch/powerpc/include/uapi/asm/errno.h:9), which x86 has as EDEADLK, 35.
static s64 ask_linux(u64 number, u64 a = 0, u64 b = 0, u64 c = 0, u64 d = 0, u64 e = 0, u64 f = 0) {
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

// x86's system calls on powerpc

static constexpr struct {
    u16 guest, host;
} same_calls[] = {
    {linux_read, 3}, {linux_write, 4}, {linux_open, 5}, {linux_close, 6}, {linux_stat, 106}, {linux_fstat, 108},
    {linux_lstat, 107}, {linux_poll, 167}, {linux_lseek, 19}, {linux_mmap, 90}, {linux_mprotect, 125}, {linux_munmap, 91},
    {linux_rt_sigaction, 173}, {linux_rt_sigprocmask, 174}, {linux_ioctl, 54}, {linux_pread64, 179}, {linux_pwrite64, 180},
    {linux_readv, 145}, {linux_writev, 146}, {linux_access, 33}, {linux_pipe, 42}, {linux_select, 142},
    {linux_sched_yield, 158}, {linux_mremap, 163}, {linux_msync, 144}, {linux_mincore, 206}, {linux_madvise, 205},
    {linux_dup, 41}, {linux_dup2, 63}, {linux_pause, 29}, {linux_nanosleep, 162}, {linux_getitimer, 105}, {linux_alarm, 27},
    {linux_setitimer, 104}, {linux_getpid, 20}, {linux_sendfile, 186}, {linux_socket, 326}, {linux_connect, 328},
    {linux_shutdown, 338}, {linux_socketpair, 333}, {linux_clone, 120}, {linux_execve, 11}, {linux_wait4, 114}, {linux_kill, 37},
    {linux_uname, 122}, {linux_fcntl, 55}, {linux_flock, 143}, {linux_fsync, 118}, {linux_fdatasync, 148},
    {linux_truncate, 92}, {linux_ftruncate, 93}, {linux_getcwd, 182}, {linux_chdir, 12}, {linux_fchdir, 133},
    {linux_rename, 38}, {linux_mkdir, 39}, {linux_rmdir, 40}, {linux_creat, 8}, {linux_link, 9}, {linux_unlink, 10},
    {linux_symlink, 83}, {linux_readlink, 85}, {linux_chmod, 15}, {linux_fchmod, 94}, {linux_chown, 181}, {linux_fchown, 95},
    {linux_lchown, 16}, {linux_umask, 60}, {linux_gettimeofday, 78}, {linux_getrlimit, 190}, {linux_getrusage, 77},
    {linux_sysinfo, 116}, {linux_times, 43}, {linux_getuid, 24}, {linux_getgid, 47}, {linux_setuid, 23}, {linux_setgid, 46},
    {linux_geteuid, 49}, {linux_getegid, 50}, {linux_setpgid, 57}, {linux_getppid, 64}, {linux_getpgrp, 65}, {linux_setsid, 66},
    {linux_setreuid, 70}, {linux_setregid, 71}, {linux_getgroups, 80}, {linux_setgroups, 81}, {linux_setresuid, 164},
    {linux_getresuid, 165}, {linux_setresgid, 169}, {linux_getresgid, 170}, {linux_getpgid, 132}, {linux_getsid, 147},
    {linux_rt_sigpending, 175}, {linux_rt_sigsuspend, 178}, {linux_utime, 30}, {linux_mknod, 14}, {linux_statfs, 99},
    {linux_fstatfs, 100}, {linux_getpriority, 96}, {linux_setpriority, 97}, {linux_sched_setparam, 154},
    {linux_sched_getparam, 155}, {linux_sched_setscheduler, 156}, {linux_sched_getscheduler, 157},
    {linux_sched_get_priority_max, 159}, {linux_sched_get_priority_min, 160}, {linux_mlock, 150}, {linux_munlock, 151},
    {linux_prctl, 171}, {linux_setrlimit, 75}, {linux_sync, 36}, {linux_gettid, 207}, {linux_readahead, 191},
    {linux_setxattr, 209}, {linux_lsetxattr, 210}, {linux_fsetxattr, 211}, {linux_getxattr, 212}, {linux_lgetxattr, 213},
    {linux_fgetxattr, 214}, {linux_listxattr, 215}, {linux_llistxattr, 216}, {linux_flistxattr, 217}, {linux_removexattr, 218},
    {linux_lremovexattr, 219}, {linux_fremovexattr, 220}, {linux_tkill, 208}, {linux_time, 13}, {linux_futex, 221},
    {linux_sched_setaffinity, 222}, {linux_sched_getaffinity, 223}, {linux_getdents64, 202}, {linux_set_tid_address, 232},
    {linux_fadvise64, 233}, {linux_clock_settime, 245}, {linux_clock_gettime, 246}, {linux_clock_getres, 247},
    {linux_clock_nanosleep, 248}, {linux_tgkill, 250}, {linux_utimes, 251}, {linux_openat, 286}, {linux_mkdirat, 287},
    {linux_mknodat, 288}, {linux_fchownat, 289}, {linux_futimesat, 290}, {linux_newfstatat, 291}, {linux_unlinkat, 292},
    {linux_renameat, 293}, {linux_linkat, 294}, {linux_symlinkat, 295}, {linux_readlinkat, 296}, {linux_fchmodat, 297},
    {linux_faccessat, 298}, {linux_pselect6, 280}, {linux_ppoll, 281}, {linux_utimensat, 304}, {linux_fallocate, 309},
    {linux_dup3, 316}, {linux_pipe2, 317}, {linux_preadv, 320}, {linux_pwritev, 321}, {linux_prlimit64, 325}, {linux_syncfs, 348},
    {linux_getcpu, 302}, {linux_renameat2, 357}, {linux_getrandom, 359}, {linux_memfd_create, 360},
    {linux_copy_file_range, 379}, {linux_statx, 383}, {linux_close_range, 436}, {linux_faccessat2, 439}, {linux_fchmodat2, 452},
};

struct host_calls {
    u16 of[guest_calls] = {};                         // 0: none
    constexpr host_calls() {
        for (auto &c : same_calls)
            of[c.guest] = c.host;
    }
};
static constexpr host_calls host_call;

// Bits that have another place in powerpc's numbers. Both masks have as many bits; fields keep their values.
struct moved_bits {
    u32 guest, host;
};

template <u64 count> static u64 to_host(const moved_bits (&bits)[count], u64 value, u64 kept) {
    u64 result = value & kept;
    for (const moved_bits &m : bits)
        result |= (value & m.guest) >> __builtin_ctz(m.guest) << __builtin_ctz(m.host);
    return result;
}

template <u64 count> static u64 to_guest(const moved_bits (&bits)[count], u64 value, u64 kept) {
    u64 result = value & kept;
    for (const moved_bits &m : bits)
        result |= (value & m.host) >> __builtin_ctz(m.host) << __builtin_ctz(m.guest);
    return result;
}

// asm-generic/fcntl.h, and arch/powerpc/include/uapi/asm/fcntl.h:5-8: O_DIRECT, O_LARGEFILE, O_DIRECTORY, O_NOFOLLOW
static constexpr moved_bits open_bits[] = {{0x4000, 0x20000}, {0x8000, 0x10000}, {0x10000, 0x4000}, {0x20000, 0x8000}};
constexpr u64 open_kept = ~0x3C000ull;

// asm-generic/mman.h, and arch/powerpc/include/uapi/asm/mman.h:17-22: MAP_LOCKED, MAP_NORESERVE
static constexpr moved_bits map_bits[] = {{0x2000, 0x80}, {0x4000, 0x40}};
constexpr u64 map_kept = ~0x60C0ull;

static u64 host_rights(u64 rights) {                  // x86 reads what it may write or execute; the host executes nothing of it
    return (rights & 7 ? u64(readable) : 0) | (rights & 2 ? u64(writable) : 0) | (rights & strong_memory ? u64(strong_access) : 0);
}

// The settings of a terminal: asm-generic/termbits.h, arch/powerpc/include/uapi/asm/termbits.h
struct guest_terminal {
    u32 mode[4];                                      // input, output, control, local
    u8 line, character[19];
};
struct host_terminal {
    u32 mode[4];
    u8 character[19], line;
    u32 input_speed, output_speed;
};
static constexpr moved_bits input_bits[] = {{0x200, 0x1000}, {0x400, 0x200}, {0x1000, 0x400}};   // IUCLC, IXON, IXOFF
static constexpr moved_bits output_bits[] = {                  // OLCUC, ONLCR, NL, CR, TAB, BS, VT, FF
    {0x2, 0x4}, {0x4, 0x2}, {0x100, 0x100}, {0x600, 0x3000}, {0x1800, 0xC00}, {0x2000, 0x8000}, {0x4000, 0x10000}, {0x8000, 0x4000},
};
static constexpr moved_bits control_bits[] = {{0xFF0, 0xFF00}};  // CSIZE to CLOCAL
static constexpr moved_bits local_bits[] = {  // ISIG, ICANON, XCASE, ECHOE, ECHOK, ECHONL, NOFLSH, TOSTOP, ECHOCTL, ECHOPRT,
    {0x1, 0x80}, {0x2, 0x100}, {0x4, 0x4000}, {0x10, 0x2}, {0x20, 0x4}, {0x40, 0x10}, {0x80, 0x80000000}, {0x100, 0x400000},
    {0x200, 0x40}, {0x400, 0x20}, {0x800, 0x1}, {0x1000, 0x800000}, {0x4000, 0x20000000}, {0x8000, 0x400}, {0x10000, 0x10000000},
};                                            // ECHOKE, FLUSHO, PENDIN, IEXTEN, EXTPROC
// where powerpc has x86's characters: VINTR, VQUIT, VERASE, VKILL, VEOF, VTIME, VMIN, VSWTC, VSTART, VSTOP, VSUSP, VEOL,
// VREPRINT, VDISCARD, VWERASE, VLNEXT, VEOL2
static constexpr u8 character_at[] = {0, 1, 2, 3, 4, 7, 5, 9, 13, 14, 12, 6, 11, 16, 10, 15, 8};

// The speed is the last field: up to 38400 as x86 has it; x86 then has "another speed" and 57600 up, powerpc 57600 up and
// "another speed" at the end.
static u32 host_speed(u32 control) {
    u32 speed = (control & 15) | (control >> 8 & 16);
    return speed < 16 ? speed : speed == 16 ? 31 : speed - 1;
}

static u32 guest_speed(u32 control) {
    u32 speed = control & 31;
    speed = speed < 16 ? speed : speed == 31 ? 16 : speed + 1;
    return (speed & 15) | (speed & 16) << 8;
}

static s64 terminal(u64 file, u64 request, guest_terminal *g, bool set) {
    host_terminal h{};
    if (set) {
        h.mode[0] = u32(to_host(input_bits, g->mode[0], 0x69FF));
        h.mode[1] = u32(to_host(output_bits, g->mode[1], 0xF9));
        h.mode[2] = u32(to_host(control_bits, g->mode[2], 0xE0000000)) | host_speed(g->mode[2]);
        h.mode[3] = u32(to_host(local_bits, g->mode[3], 0x8));
        for (u32 k = 0; k < sizeof character_at; k++)
            h.character[character_at[k]] = g->character[k];
        h.line = g->line;
    }
    s64 r = ask_linux(host_call.of[linux_ioctl], file, request, reinterpret_cast<u64>(&h));
    if (r < 0 || set)
        return r;
    *g = {};
    g->mode[0] = u32(to_guest(input_bits, h.mode[0], 0x69FF));
    g->mode[1] = u32(to_guest(output_bits, h.mode[1], 0xF9));
    g->mode[2] = u32(to_guest(control_bits, h.mode[2], 0xE0000000)) | guest_speed(h.mode[2]);
    g->mode[3] = u32(to_guest(local_bits, h.mode[3], 0x8));
    for (u32 k = 0; k < sizeof character_at; k++)
        g->character[k] = h.character[character_at[k]];
    g->line = h.line;
    return r;
}

// asm-generic/ioctls.h; arch/powerpc/include/uapi/asm/ioctls.h, its _IO, _IOR and _IOW by arch/powerpc's ioctl.h:5-11
static s64 control(u64 file, u64 request, u64 a) {
    switch (u32(request)) {
    case 0x5401: return terminal(file, 0x402C7413, reinterpret_cast<guest_terminal *>(a), false);    // TCGETS
    case 0x5402: return terminal(file, 0x802C7414, reinterpret_cast<guest_terminal *>(a), true);     // TCSETS
    case 0x5403: return terminal(file, 0x802C7415, reinterpret_cast<guest_terminal *>(a), true);     // TCSETSW
    case 0x5404: return terminal(file, 0x802C7416, reinterpret_cast<guest_terminal *>(a), true);     // TCSETSF
    case 0x5409: request = 0x2000741D; break;         // TCSBRK
    case 0x540A: request = 0x2000741E; break;         // TCXONC
    case 0x540B: request = 0x2000741F; break;         // TCFLSH
    case 0x540F: request = 0x40047477; break;         // TIOCGPGRP
    case 0x5410: request = 0x80047476; break;         // TIOCSPGRP
    case 0x5413: request = 0x40087468; break;         // TIOCGWINSZ
    case 0x5414: request = 0x80087467; break;         // TIOCSWINSZ
    case 0x541B: request = 0x4004667F; break;         // FIONREAD
    case 0x5421: request = 0x8004667E; break;         // FIONBIO
    case 0x5450: request = 0x20006602; break;         // FIONCLEX
    case 0x5451: request = 0x20006601; break;         // FIOCLEX
    case 0x540E: case 0x5422: case 0x5429: break;     // TIOCSCTTY, TIOCNOTTY, TIOCGSID
    default: return not_a_terminal;
    }
    return ask_linux(host_call.of[linux_ioctl], file, request, a);
}

s64 system_call(u64 number, u64 a, u64 b, u64 c, u64 d, u64 e, u64 f) {
    const u64 host = number < guest_calls ? host_call.of[number] : 0;
    if (!host)
        return no_such_call;
    switch (number) {
    case linux_ioctl: return control(a, b, c);
    case linux_open: case linux_pipe2: b = to_host(open_bits, b, open_kept); break;
    case linux_openat: c = to_host(open_bits, c, open_kept); break;
    case linux_mprotect: c = host_rights(c) | (c & ~0xFull & ~strong_memory); break;
    case linux_mmap: c = host_rights(c), d = to_host(map_bits, d, map_kept); break;
    case linux_clone: return ask_linux(host, a, b, c, e, d);   // the last two the other way (arch/powerpc/Kconfig: CLONE_BACKWARDS)
    case linux_fcntl:
        if (u32(b) == 4)                              // F_SETFL
            c = to_host(open_bits, c, open_kept);
        if (u32(b) != 3)                              // F_GETFL
            break;
        s64 r = ask_linux(host, a, b);
        return r < 0 ? r : s64(to_guest(open_bits, u64(r), open_kept));
    }
    return ask_linux(host, a, b, c, d, e, f);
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

bool system_hide(u64 at, u64 size, bool hidden) { return ask_linux(call_mprotect, at, size, hidden ? 0 : readable) == 0; }

bool system_run(u64 at, u64 size, bool write) { return ask_linux(call_mprotect, at, size, readable | runnable | (write ? writable : 0)) == 0; }

u64 system_code_memory(u64 size) {
    const s64 r = ask_linux(call_mmap, 0, 2 * size, readable | writable | runnable, map_private | map_anonymous | map_no_reserve, u64(-1), 0);
    if (r <= 0)
        return 0;
    const u64 at = (u64(r) + size - 1) & -size, before = at - u64(r);
    if (before)
        ask_linux(host_call.of[linux_munmap], u64(r), before);
    ask_linux(host_call.of[linux_munmap], at + size, size - before);
    return at;
}

// What a handler with SA_SIGINFO gets. asm-generic/siginfo.h: from its 16th byte on the address; the code is 1 (SEGV_MAPERR) or
// 2 (SEGV_ACCERR) for an access. Which of the two is not asked: qemu-ppc64 has 1 for both (linux-user/ppc/cpu_loop.c).
// arch/powerpc/include/uapi/asm/ucontext.h, sigcontext.h, elf.h: the registers are gp_regs, of which number 32 is the
// instruction (ptrace.h, PT_NIP).
struct signal_information {
    int number, error, code, room;
    u64 address;
};
struct signal_context {
    u64 flags, link, stack[3], mask[16];
    u64 unused[4], signal, handler, old_mask, registers_at;
    u64 registers[48];
};
constexpr u64 fault_signal = 11, with_information = 4;           // SIGSEGV, SA_SIGINFO

static bool (*handle_fault)(system_fault &);

extern "C" void p18_linux_fault(int number, const signal_information *i, signal_context *c) {
    system_fault f = {i->code != 1 && i->code != 2, i->address, c->registers[32], c->registers};
    if (handle_fault(f)) {
        c->registers[32] = f.pc;
        return;
    }
    // once more, with nobody to handle it: the access is made again, or the signal sent
    const u64 ordinary[4] = {};
    ask_linux(host_call.of[linux_rt_sigaction], fault_signal, reinterpret_cast<u64>(ordinary), 0, 8);
    if (f.sent)
        ask_linux(host_call.of[linux_tgkill], u64(ask_linux(host_call.of[linux_getpid])), u64(ask_linux(host_call.of[linux_gettid])), u64(number));
}

fault_setting system_catch_faults(bool (*handler)(system_fault &)) {
    enum : u64 { unblock = 1, ignore = 1 };           // SIG_UNBLOCK, SIG_IGN
    handle_fault = handler;
    const u64 action[4] = {reinterpret_cast<u64>(p18_linux_fault), with_information, 0, 0}, bit = u64{1} << (fault_signal - 1);
    u64 before[4] = {}, blocked = 0;
    ask_linux(host_call.of[linux_rt_sigaction], fault_signal, reinterpret_cast<u64>(action), reinterpret_cast<u64>(before), 8);
    ask_linux(host_call.of[linux_rt_sigprocmask], unblock, reinterpret_cast<u64>(&bit), reinterpret_cast<u64>(&blocked), 8);
    return {before[0] == ignore, (blocked & bit) != 0};
}

// linux/futex.h: FUTEX_WAIT, FUTEX_WAKE, FUTEX_PRIVATE_FLAG
void system_wait(u32 *at, u32 value) { ask_linux(call_futex, reinterpret_cast<u64>(at), 0 | 128, value); }
void system_wake(u32 *at, u32 count) { ask_linux(call_futex, reinterpret_cast<u64>(at), 1 | 128, count); }

// linux/sched.h: CLONE_SETTLS (r13 on 64 bits: arch/powerpc/kernel/process.c, copy_thread), CLONE_PARENT_SETTID, which is written
// before the new thread runs (kernel/fork.c, kernel_clone), CLONE_CHILD_CLEARTID
s64 system_start_thread(u64 flags, u64 stack, void *own, u32 *number, u64 clear) {
    register u64 r0 asm("r0") = host_call.of[linux_clone];
    register u64 r3 asm("r3") = flags | 0x80000 | 0x100000 | (clear ? 0x200000 : 0);
    register u64 r4 asm("r4") = stack - 128;          // a frame whose back chain is 0, as new memory is
    register u64 r5 asm("r5") = reinterpret_cast<u64>(number);
    register u64 r6 asm("r6") = reinterpret_cast<u64>(own);
    register u64 r7 asm("r7") = clear;
    asm volatile("sc\n\tbns+ 0,1f\n\tneg 3,3\n1:\tcmpdi 0,3,0\n\tbne 0,2f\n\t"
                 "mtlr 3\n\tmr 3,13\n\tbl p18_thread_begin\n\tnop\n\ttrap\n2:"
                 : "+r"(r0), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                 : : "r8", "r9", "r10", "r11", "r12", "cr0", "ctr", "lr", "xer", "memory");
    return s64(r3);
}

s64 system_write(u64 file, u64 at, u64 count) { return ask_linux(call_write, file, at, count); }

// Between the two calls there is no stack, so no signal may come (SIG_SETMASK).
void system_exit_thread(u64 status, u64 at, u64 size) {
    if (size) {
        const u64 all = ~u64{0};
        ask_linux(host_call.of[linux_rt_sigprocmask], 2, reinterpret_cast<u64>(&all), 0, 8);
        register u64 r3 asm("r3") = at;
        register u64 r4 asm("r4") = size;
        register u64 r14 asm("r14") = status;
        asm volatile("li 0,%0\n\tsc\n\tmr 3,14\n\tli 0,%1\n\tsc\n\ttrap" : : "i"(u64(call_munmap)), "i"(u64(call_exit)), "r"(r3), "r"(r4), "r"(r14) : "r0", "memory");
    }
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
    given_file = 2, given_page = 6, given_user = 11, given_effective_user = 12, given_group = 13, given_effective_group = 14,
    given_clock_ticks = 17, given_secure = 23, given_random = 25, given_path = 31,
};

// `stack`: the count, the arguments, 0, the variables, 0, and the pairs of the auxiliary vector.
extern "C" [[noreturn, gnu::used]] void p18_linux_start(const u64 *stack) {
    start_values v{};
    v.file = no_file;
    v.arguments = *stack++;
    v.argument = reinterpret_cast<const u8 *const *>(stack);
    stack += v.arguments + 1;
    v.variable = reinterpret_cast<const u8 *const *>(stack);
    while (*stack++)
        v.variables++;
    for (; stack[0]; stack += 2)
        switch (stack[0]) {
        case given_file: v.file = stack[1]; break;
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
