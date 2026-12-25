// The system calls of an x86-64 Linux program. The number is in EAX, the arguments in RDI, RSI, RDX, R10, R8 and R9, the
// result in RAX. The numbers are x86's own, and so is what the host is asked (system.h): here everything in memory goes
// between the guest's byte order and the host's. What a call names in memory is taken to be there; only the host answers
// with "bad address". Structures: asm/stat.h, asm-generic/statfs.h, linux/stat.h, linux/resource.h and others of
// linux-libc-dev 6.12.38 for amd64.
#include "runtime.h"

#include "../routines/routine.h"

namespace p18 {

static const char *call_name(u64 number) {
    switch (number) {
#define CALL(n, name) case n: return #name;
#include "syscalls.inc"
#undef CALL
    }
    return nullptr;
}

// Numbers, texts and bytes only: the host reads and writes them as they are.
static constexpr u16 plain_calls[] = {
    linux_read, linux_write, linux_close, linux_lseek, linux_msync, linux_mincore, linux_madvise, linux_pread64, linux_pwrite64,
    linux_access, linux_sched_yield, linux_dup, linux_dup2, linux_dup3, linux_alarm, linux_getpid, linux_socket,
    linux_shutdown, linux_kill, linux_tkill, linux_tgkill, linux_flock, linux_fsync, linux_fdatasync, linux_truncate,
    linux_ftruncate, linux_getcwd, linux_chdir, linux_fchdir, linux_rename, linux_mkdir, linux_rmdir, linux_creat, linux_link,
    linux_unlink, linux_symlink, linux_readlink, linux_chmod, linux_fchmod, linux_chown, linux_fchown, linux_lchown,
    linux_umask, linux_getuid, linux_getgid, linux_setuid, linux_setgid, linux_geteuid, linux_getegid, linux_setpgid,
    linux_getppid, linux_getpgrp, linux_setsid, linux_setreuid, linux_setregid, linux_setresuid, linux_setresgid, linux_getpgid,
    linux_getsid, linux_mknod, linux_getpriority, linux_setpriority, linux_sched_getscheduler, linux_sched_get_priority_max,
    linux_sched_get_priority_min, linux_mlock, linux_munlock, linux_sync, linux_gettid, linux_readahead, linux_setxattr,
    linux_lsetxattr, linux_fsetxattr, linux_getxattr, linux_lgetxattr, linux_fgetxattr, linux_listxattr, linux_llistxattr,
    linux_flistxattr, linux_removexattr, linux_lremovexattr, linux_fremovexattr, linux_set_tid_address, linux_fadvise64,
    linux_open, linux_openat, linux_mkdirat, linux_mknodat, linux_fchownat, linux_unlinkat, linux_renameat, linux_linkat,
    linux_symlinkat, linux_readlinkat, linux_fchmodat, linux_faccessat, linux_fallocate, linux_syncfs, linux_renameat2,
    linux_getrandom, linux_memfd_create, linux_close_range, linux_faccessat2, linux_fchmodat2,
};

struct plain {
    bool is[guest_calls] = {};
    constexpr plain() {
        for (u16 number : plain_calls)
            is[number] = true;
    }
};
static constexpr plain plain_call;

// Structures in memory. Their fields are written as digits, each the size of a number in bytes; padding counts as numbers.
static constexpr char number_4[] = "4", number_8[] = "8", two_4[] = "44", two_8[] = "88", four_8[] = "8888",
    of_stat[] = "888" "4444" "8888888888888", of_statx[] = "448444228888" "844844844844" "4444" "8448" "4444" "888888888",
    of_statfs[] = "8888888448888888", of_sysinfo[] = "8888888888224" "8844", of_usage[] = "888888888" "888888888",
    of_lock[] = "2248844", of_window[] = "2222", of_poll[] = "422", of_terminal[] = "4444" "1111111111" "1111111111";

static constexpr u64 size_of(const char *fields) {
    u64 size = 0;
    while (*fields)
        size += u64(*fields++ - '0');
    return size;
}
static_assert(size_of(of_stat) == 144 && size_of(of_statx) == 256 && size_of(of_statfs) == 120 && size_of(of_sysinfo) == 112 &&
              size_of(of_usage) == 144 && size_of(of_lock) == 32 && size_of(of_poll) == 8 && size_of(of_terminal) == 36);

struct part {
    u8 argument;                                      // counted from 0
    bool back;                                        // the call may write it
    const char *fields;
};
static constexpr struct {
    u16 number;
    part parts[3];
} calls_with_structures[] = {
    {linux_stat, {{1, true, of_stat}}},
    {linux_fstat, {{1, true, of_stat}}},
    {linux_lstat, {{1, true, of_stat}}},
    {linux_newfstatat, {{2, true, of_stat}}},
    {linux_statx, {{4, true, of_statx}}},
    {linux_statfs, {{1, true, of_statfs}}},
    {linux_fstatfs, {{1, true, of_statfs}}},
    {linux_sysinfo, {{0, true, of_sysinfo}}},
    {linux_pipe, {{0, true, two_4}}},
    {linux_pipe2, {{0, true, two_4}}},
    {linux_socketpair, {{3, true, two_4}}},
    {linux_sendfile, {{2, true, number_8}}},
    {linux_copy_file_range, {{1, true, number_8}, {3, true, number_8}}},
    {linux_nanosleep, {{0, false, two_8}, {1, true, two_8}}},
    {linux_clock_nanosleep, {{2, false, two_8}, {3, true, two_8}}},
    {linux_clock_gettime, {{1, true, two_8}}},
    {linux_clock_getres, {{1, true, two_8}}},
    {linux_clock_settime, {{1, false, two_8}}},
    {linux_gettimeofday, {{0, true, two_8}, {1, true, two_4}}},
    {linux_time, {{0, true, number_8}}},
    {linux_times, {{0, true, four_8}}},
    {linux_getitimer, {{1, true, four_8}}},
    {linux_setitimer, {{1, false, four_8}, {2, true, four_8}}},
    {linux_utime, {{1, false, two_8}}},
    {linux_utimes, {{1, false, four_8}}},
    {linux_futimesat, {{2, false, four_8}}},
    {linux_utimensat, {{2, false, four_8}}},
    {linux_getrlimit, {{1, true, two_8}}},
    {linux_setrlimit, {{1, false, two_8}}},
    {linux_prlimit64, {{2, false, two_8}, {3, true, two_8}}},
    {linux_getrusage, {{1, true, of_usage}}},
    {linux_wait4, {{1, true, number_4}, {3, true, of_usage}}},
    {linux_getresuid, {{0, true, number_4}, {1, true, number_4}, {2, true, number_4}}},
    {linux_getresgid, {{0, true, number_4}, {1, true, number_4}, {2, true, number_4}}},
    {linux_getcpu, {{0, true, number_4}, {1, true, number_4}}},
    {linux_sched_getparam, {{1, true, number_4}}},
    {linux_sched_setparam, {{1, false, number_4}}},
    {linux_sched_setscheduler, {{2, false, number_4}}},
    {linux_rt_sigpending, {{0, true, number_8}}},
};

// Where the host's system writes itself into the guest's memory: the arguments with the address and the number of bytes. What
// comes through a copy the runtime writes, and its fault is as good as the guest's.
static constexpr struct {
    u16 number;
    u8 at, bytes;
} calls_that_write[] = {
    {linux_read, 1, 2}, {linux_pread64, 1, 2}, {linux_getdents64, 1, 2}, {linux_getcwd, 0, 1}, {linux_readlink, 1, 2},
    {linux_readlinkat, 2, 3}, {linux_getrandom, 0, 1}, {linux_getxattr, 2, 3}, {linux_lgetxattr, 2, 3}, {linux_fgetxattr, 2, 3},
    {linux_listxattr, 1, 2}, {linux_llistxattr, 1, 2}, {linux_flistxattr, 1, 2},
};

static void open_for(u64 number, const u64 (&a)[6]) {
    for (auto &c : calls_that_write)
        if (c.number == number)
            return going_to_write(a[c.at], a[c.bytes]);
    switch (number) {
    case linux_mincore: return going_to_write(a[2], (a[1] + guest_page - 1) / guest_page);
    case linux_uname: return going_to_write(a[0], 6 * 65);
    case linux_prctl:
        if (u32(a[0]) == 16)                          // linux/prctl.h: PR_GET_NAME
            going_to_write(a[1], 16);
        return;
    case linux_madvise:                               // asm-generic/mman-common.h: MADV_DONTNEED, FREE, REMOVE, DONTNEED_LOCKED take
        if (u32(a[2]) == 4 || u32(a[2]) == 8 || u32(a[2]) == 9 || u32(a[2]) == 24)               // what is there away
            code_changes(a[0], a[0] + a[1]);
    }
}

template <class T> static void turn(u64 &to, u64 &from) {
    T value;
    __builtin_memcpy(&value, reinterpret_cast<const void *>(from), sizeof value);
    value = turned(value);
    __builtin_memcpy(reinterpret_cast<void *>(to), &value, sizeof value);
    to += sizeof value, from += sizeof value;
}

static void turn_fields(u64 to, u64 from, const char *fields, u64 count = 1) {
    while (count--)
        for (const char *f = fields; *f; f++)
            switch (*f) {
            case '1': turn<u8>(to, from); break;
            case '2': turn<u16>(to, from); break;
            case '4': turn<u32>(to, from); break;
            case '8': turn<u64>(to, from); break;
            }
}

static s64 ask(u64 number, const u64 (&a)[6]) { return system_call(number, a[0], a[1], a[2], a[3], a[4], a[5]); }

// The parts in the host's byte order, the call, and what it may have written in the guest's.
static s64 ask_with(u64 number, u64 (&a)[6], const part (&parts)[3]) {
    u64 copy[3][32], guest[3] = {};                   // statx has 256 bytes
    for (u32 k = 0; k < 3 && parts[k].fields; k++) {
        u64 &argument = a[parts[k].argument];
        if (!(guest[k] = argument))
            continue;
        argument = reinterpret_cast<u64>(copy[k]);
        turn_fields(argument, guest[k], parts[k].fields);
    }
    const s64 r = ask(number, a);
    if (r >= 0 || r == interrupted)
        for (u32 k = 0; k < 3 && parts[k].fields; k++)
            if (guest[k] && parts[k].back)
                turn_fields(guest[k], reinterpret_cast<u64>(copy[k]), parts[k].fields);
    return r;
}

// Memory for a list, as long as this lives.
class room {
public:
    explicit room(u64 size) : size(size), at(size <= sizeof small ? reinterpret_cast<u64>(small) : system_memory(size)) {}
    ~room() {
        if (at && size > sizeof small)
            system_call(linux_munmap, at, size);
    }
    room(const room &) = delete;
    explicit operator bool() const { return at; }

private:
    u64 small[128], size;

public:
    const u64 at;
};

// a[which] is a list of `count` structures.
static s64 ask_with_list(u64 number, u64 (&a)[6], u32 which, const char *fields, u64 count, bool back) {
    const u64 guest = a[which];
    if (!guest || !count)
        return ask(number, a);
    room list(count * size_of(fields));
    if (!list)
        return no_memory;
    turn_fields(a[which] = list.at, guest, fields, count);
    if (number == linux_readv || number == linux_preadv)
        for (u64 k = 0; k < count; k++)
            going_to_write(reinterpret_cast<const u64 *>(list.at)[2 * k], reinterpret_cast<const u64 *>(list.at)[2 * k + 1]);
    const s64 r = ask(number, a);
    if (r >= 0 && back)
        turn_fields(guest, list.at, fields, count);
    return r;
}

constexpr u64 most_vectors = 1024, most_groups = 65536, most_files = 1 << 20;          // UIO_MAXIOV, NGROUPS_MAX

static s64 poll(u64 number, u64 (&a)[6]) {
    if (u32(a[1]) > most_files)
        return bad_argument;
    u64 time[2], mask;
    const u64 guest_time = a[2];
    if (number == linux_ppoll) {
        if (guest_time)
            turn_fields(a[2] = reinterpret_cast<u64>(time), guest_time, two_8);
        if (a[3])
            turn_fields(reinterpret_cast<u64>(&mask), a[3], number_8), a[3] = reinterpret_cast<u64>(&mask);
    }
    const s64 r = ask_with_list(number, a, 0, of_poll, u32(a[1]), true);
    if (number == linux_ppoll && guest_time)          // what is left of it
        turn_fields(guest_time, reinterpret_cast<u64>(time), two_8);
    return r;
}

// The sets are bits in numbers of 8 bytes. The last argument of pselect6 names a mask of signals and its size.
static s64 select(u64 number, u64 (&a)[6]) {
    const u64 words = (u64(u32(a[0])) + 63) / 64;
    if (words > 1024)
        return bad_argument;
    const u64 guest[4] = {a[1], a[2], a[3], a[4]};
    room sets(3 * 8 * words + 8);
    if (!sets)
        return no_memory;
    for (u64 k = 0; k < 3; k++)
        if (guest[k])
            turn_fields(a[k + 1] = sets.at + k * 8 * words, guest[k], number_8, words);
    u64 time[2], mask, signals[2];
    if (guest[3])
        turn_fields(a[4] = reinterpret_cast<u64>(time), guest[3], two_8);
    if (number == linux_pselect6 && a[5]) {
        turn_fields(reinterpret_cast<u64>(signals), a[5], two_8);
        if (signals[0])
            turn_fields(reinterpret_cast<u64>(&mask), signals[0], number_8), signals[0] = reinterpret_cast<u64>(&mask);
        a[5] = reinterpret_cast<u64>(signals);
    }
    const s64 r = ask(number, a);
    for (u64 k = 0; k < 3 && r >= 0; k++)
        if (guest[k])
            turn_fields(guest[k], a[k + 1], number_8, words);
    if (guest[3])
        turn_fields(guest[3], reinterpret_cast<u64>(time), two_8);
    return r;
}

// linux/dirent.h: linux_dirent64: d_ino, d_off, the entry's length, its type and name.
static s64 directory(u64 (&a)[6]) {
    const s64 r = ask(linux_getdents64, a);
    for (u64 at = a[1], end = r > 0 ? at + u64(r) : at; at < end;) {
        u16 length;
        __builtin_memcpy(&length, reinterpret_cast<const void *>(at + 16), sizeof length);
        turn_fields(at, at, "882");
        at += length;
    }
    return r;
}

static s64 processors(u64 (&a)[6], bool set) {
    u64 mask[128];
    const u64 guest = a[2], size = u32(a[1]) < sizeof mask ? u32(a[1]) & ~7u : sizeof mask;
    if (set)
        turn_fields(reinterpret_cast<u64>(mask), guest, number_8, size / 8);
    a[1] = size, a[2] = reinterpret_cast<u64>(mask);
    const s64 r = ask(set ? linux_sched_setaffinity : linux_sched_getaffinity, a);
    if (!set && r > 0)
        turn_fields(guest, a[2], number_8, u64(r) / 8);
    return r;
}

static s64 file_control(u64 (&a)[6]) {
    switch (u32(a[1])) {
    case 5: case 6: case 7: case 36: case 37: case 38: {       // F_GETLK, F_SETLK, F_SETLKW, and those of open files
        static constexpr part lock[3] = {{2, true, of_lock}};
        return ask_with(linux_fcntl, a, lock);
    }
    case 0: case 1: case 2: case 3: case 4: case 8: case 9: case 10: case 11:              // F_DUPFD to F_GETSIG
    case 1030: case 1031: case 1032: case 1033: case 1034:     // F_DUPFD_CLOEXEC to F_GET_SEALS
        return ask(linux_fcntl, a);
    }
    return bad_argument;
}

static s64 device_control(u64 (&a)[6]) {
    static constexpr struct {
        u32 request;
        part parts[3];
    } known[] = {
        {0x5401, {{2, true, of_terminal}}},      // TCGETS, TCSETS, TCSETSW, TCSETSF
        {0x5402, {{2, false, of_terminal}}},
        {0x5403, {{2, false, of_terminal}}},
        {0x5404, {{2, false, of_terminal}}},
        {0x5413, {{2, true, of_window}}},             // TIOCGWINSZ, TIOCSWINSZ
        {0x5414, {{2, false, of_window}}},
        {0x540F, {{2, true, number_4}}},              // TIOCGPGRP, TIOCSPGRP, TIOCGSID, FIONREAD, FIONBIO
        {0x5410, {{2, false, number_4}}},
        {0x5429, {{2, true, number_4}}},
        {0x541B, {{2, true, number_4}}},
        {0x5421, {{2, false, number_4}}},
    };
    for (auto &k : known)
        if (k.request == u32(a[1]))
            return ask_with(linux_ioctl, a, k.parts);
    return ask(linux_ioctl, a);                       // a number, or a request the host's side does not know
}

// The process as a copy. A child that would share its parent's memory until it starts another program gets a copy too, and
// its parent waits as it would have; a thread is not to be had.
static s64 fork(state *s, u64 flags, u64 stack, u64 parent, u64 child, u64 thread_area) {
    enum : u64 { memory = 0x100, waits = 0x4000, thread = 0x10000, sets_area = 0x80000, tells_parent = 0x100000, tells_child = 0x1000000 };
    if (flags & thread || (flags & memory && !(flags & waits)))
        refuse("for a thread (clone)");
    const u64 passed[6] = {flags & ~(memory | sets_area | tells_parent | tells_child), 0, 0, child, 0, 0};       // linux/sched.h
    const s64 r = ask(linux_clone, passed);
    if (r > 0 && flags & tells_parent)
        *reinterpret_cast<u32 *>(parent) = turned(u32(r));
    if (r == 0) {
        if (stack)
            s->gpr[4] = stack;
        if (flags & sets_area)
            s->fs_base = thread_area;
        if (flags & tells_child)
            *reinterpret_cast<u32 *>(child) = turned(u32(system_call(linux_gettid)));
    }
    return r;
}

static s64 execute(u64 (&a)[6]) {
    u64 count[2] = {};
    for (u32 k = 0; k < 2; k++)
        if (const u64 *list = reinterpret_cast<const u64 *>(a[k + 1]))
            while (list[count[k]])
                count[k]++;
    room lists(8 * (count[0] + 1 + count[1] + 1));
    if (!lists)
        return no_memory;
    for (u64 k = 0, at = lists.at; k < 2; at += 8 * (count[k++] + 1)) {
        turn_fields(at, a[k + 1], number_8, count[k]);
        reinterpret_cast<u64 *>(at)[count[k]] = 0;
        a[k + 1] = at;
    }
    return ask(linux_execve, a);
}

static s64 connect(u64 (&a)[6]) {
    struct {
        u16 family;
        u8 rest[126];
    } address;                                        // linux/socket.h: 128 bytes at most
    const u64 size = u32(a[2]), guest = a[1];
    if (size < 2 || size > sizeof address)
        return bad_argument;
    __builtin_memcpy(&address, reinterpret_cast<const void *>(guest), size);
    address.family = turned(address.family);
    if (address.family == 10)                         // AF_INET6: sin6_scope_id is a number, the others have the network's order
        turn_fields(reinterpret_cast<u64>(&address) + 24, reinterpret_cast<u64>(&address) + 24, number_4);
    a[1] = reinterpret_cast<u64>(&address);
    return ask(linux_connect, a);
}

// Linux arch/x86/kernel/process_64.c, do_arch_prctl_64
static s64 segment_base(state *s, u64 what, u64 value) {
    switch (u32(what)) {
    case 0x1001: s->gs_base = value; return 0;        // ARCH_SET_GS, SET_FS, GET_FS, GET_GS (asm/prctl.h)
    case 0x1002: s->fs_base = value; return 0;
    case 0x1003: *reinterpret_cast<u64 *>(value) = turned(s->fs_base); return 0;
    case 0x1004: *reinterpret_cast<u64 *>(value) = turned(s->gs_base); return 0;
    }
    return bad_argument;
}

static s64 answer(state *s) {
    u64 a[6] = {s->gpr[7], s->gpr[6], s->gpr[2], s->gpr[10], s->gpr[8], s->gpr[9]};
    const u64 number = u32(s->gpr[0]);                // Linux arch/x86/entry/syscall_64.c:37, 59
    open_for(number, a);
    if (number < guest_calls && plain_call.is[number])
        return ask(number, a);
    switch (number) {
    case linux_exit: report_code(); system_exit_thread(a[0]);
    case linux_exit_group: report_code(); system_exit(a[0]);
    case linux_mmap:
        if ((a[3] & 0x22) != 0x22)                    // asm-generic/mman-common.h: not MAP_PRIVATE and MAP_ANONYMOUS, so others
            s->alone = 0;                             // may write it, a private one's file too
        return memory_call(number, a);
    case linux_brk: case linux_munmap: case linux_mprotect: case linux_mremap: return memory_call(number, a);
    case linux_rt_sigaction: case linux_rt_sigprocmask: case linux_sigaltstack: case linux_rt_sigsuspend: case linux_pause:
        return signal_call(number, a);
    case linux_arch_prctl: return segment_base(s, a[0], a[1]);
    case linux_fork: return fork(s, 17, 0, 0, 0, 0);  // SIGCHLD
    case linux_vfork: return fork(s, 0x4000 | 17, 0, 0, 0, 0);
    case linux_clone: return fork(s, a[0], a[1], a[2], a[3], a[4]);
    case linux_execve: return with_guest_faults(execute, a);
    case linux_fcntl: return file_control(a);
    case linux_ioctl: return device_control(a);
    case linux_getdents64: return directory(a);
    case linux_poll: case linux_ppoll: return poll(number, a);
    case linux_select: case linux_pselect6: return select(number, a);
    case linux_sched_getaffinity: return processors(a, false);
    case linux_sched_setaffinity: return processors(a, true);
    case linux_connect: return connect(a);
    case linux_readv: case linux_writev: case linux_preadv: case linux_pwritev:
        return u32(a[2]) > most_vectors ? bad_argument : ask_with_list(number, a, 1, two_8, u32(a[2]), false);
    case linux_getgroups: case linux_setgroups:
        return u32(a[0]) > most_groups ? bad_argument : ask_with_list(number, a, 1, number_4, u32(a[0]), number == linux_getgroups);
    case linux_uname: {                               // 6 names of 65 bytes, the fifth the machine's (linux/utsname.h)
        const s64 r = ask(number, a);
        if (r == 0)
            __builtin_memcpy(reinterpret_cast<void *>(a[0] + 4 * 65), "x86_64", 7);
        return r;
    }
    case linux_prctl:
        switch (u32(a[0])) {                          // linux/prctl.h: those with numbers and texts only
        case 1: case 3: case 4: case 7: case 8: case 15: case 16: case 23: case 36: case 38: case 39: return ask(number, a);
        }
        return bad_argument;
    case linux_futex:                                 // linux/futex.h: the operation without its two options
        switch (u32(a[1]) & 0x7F) {
        case 0: case 9: {                             // waits while the number in memory is the one given
            static constexpr part time[3] = {{3, false, two_8}};
            a[2] = turned(u32(a[2]));
            return ask_with(number, a, time);
        }
        case 1: case 10: return ask(number, a);       // wakes
        }
        break;
    case linux_set_robust_list: case linux_rseq:      // the kernel would read and write them in the host's byte order; a C
    case linux_clone3:                                // library does without them
        return no_such_call;
    }
    for (auto &c : calls_with_structures)
        if (c.number == number)
            return ask_with(number, a, c.parts);
    if (const char *name = call_name(number))
        (message() << "p18: the program asks for " << name << ", system call " << number << ", at " << hex{s->rip}
                   << ", which the runtime does not have").end();
    return no_such_call;
}

extern "C" u64 p18_syscall(state *s) {
    s->gpr[0] = u64(answer(s));
    if (drop_stack_soon)
        p18_drop_stack(s, s->gpr[1]);
    return s->gpr[1];
}

void refuse(const char *what) { (message() << "p18: the program asks " << what << " which the runtime does not have").end(); }

// A selector into a segment register. Linux's flat segments for programs, and none but for SS: their base is 0.
extern "C" u64 p18_trap(state *, u64 vector, u64 error);
extern "C" void p18_load_segment(state *s, u64 which, u64 selector) {
    if (which == seg_ss ? selector != 0x2B : selector > 3 && selector != 0x23 && selector != 0x2B && selector != 0x33)
        p18_trap(s, 13, selector & 0xFFFC);
    s->selector[which] = u16(selector);
    if (which == seg_fs || which == seg_gs)
        (which == seg_fs ? s->fs_base : s->gs_base) = 0;
}

}  // namespace p18
