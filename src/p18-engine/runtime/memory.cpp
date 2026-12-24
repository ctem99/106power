// The guest's memory after its start: the program break and the system calls that map. Guest addresses are host addresses, so
// the host does what is asked, but for what belongs to the engine. It can do so only with pages of the guest's size.
#include "runtime.h"

#include "../order.h"

namespace p18 {

extern "C" const char __executable_start[], _end[];   // the engine and the regions, as the linker laid them out

static u64 page, break_start, break_now;

enum : u64 { may_write = 2 };                         // asm-generic/mman-common.h, asm/mman.h
enum : u64 { private_memory = 2, fixed = 0x10, anonymous = 0x20, below_2_gb = 0x40, not_reserved = 0x4000, fixed_no_replace = 0x100000 };
enum : u64 { move_fixed = 2 };                        // linux/mman.h: MREMAP_FIXED

static u64 page_up(u64 at) { return (at + guest_page - 1) & -guest_page; }
static u64 strong() { return p18_program.order == u64(order::sao) ? strong_memory : 0; }

void start_memory(u64 host_page, u64 program_end) {
    page = host_page;
    break_start = break_now = (program_end + host_page - 1) & -host_page;      // Linux fs/binfmt_elf.c:1330
}

static bool of_the_engine(u64 at, u64 size) {
    return at + size < at || (at < reinterpret_cast<u64>(_end) && reinterpret_cast<u64>(__executable_start) < at + size);
}

// The regions were made of the program's code as it lies in its file.
static void keep_code(u64 at, u64 size) {
    u64 low = 0, high = p18_program.regions;
    while (low < high) {
        u64 middle = (low + high) / 2;
        if (p18_program.region[middle].address < at)
            low = middle + 1;
        else
            high = middle;
    }
    if (low < p18_program.regions && p18_program.region[low].address - at < size)
        refuse("to change its own code");
}

// Linux mm/mmap.c, brk: the break stays where it is when it cannot be moved
static u64 move_break(u64 to) {
    if (to < break_start || to > guest_program_end)
        return break_now;
    const u64 from = page_up(break_now), end = page_up(to);
    if (end > from) {
        const u64 kind = private_memory | anonymous | fixed_no_replace;
        const s64 r = system_call(linux_mmap, from, end - from, 1 | may_write | strong(), kind, u64(-1), 0);
        if (u64(r) != from) {
            if (r > 0)
                system_call(linux_munmap, u64(r), end - from);
            return break_now;
        }
    } else if (end < from) {
        system_call(linux_munmap, end, from - end);
    }
    return break_now = to;
}

// MAP_32BIT, which only x86-64 has: from the second GB, as Linux arch/x86/kernel/sys_x86_64.c, find_start_end, says. The
// host is asked place by place, so that what the engine and the program have there stays.
static s64 map_low(u64 (&a)[6]) {
    constexpr u64 begin = 0x40000000, end = 0x80000000, longest_step = 0x100000;
    static u64 next = begin;
    const u64 size = page_up(a[1]), flags = (a[3] & ~below_2_gb) | fixed_no_replace;
    if (!a[1])
        return bad_argument;
    if (size > end - begin || size < a[1])
        return no_memory;
    const u64 step = size < longest_step ? size : longest_step;
    for (u32 round = 0; round < 2; round++, next = begin)
        for (; next <= end - size; next += step) {
            const s64 r = system_call(linux_mmap, next, a[1], a[2], flags, a[4], a[5]);
            if (r == s64(next))
                next += size;
            if (r != exists_already)
                return r;
        }
    return no_memory;
}

s64 memory_call(u64 number, u64 (&a)[6]) {
    if (page != guest_page)
        refuse("for memory by pages of 4096 bytes, which this host does not have,");
    switch (number) {
    case linux_brk:
        return s64(move_break(a[0]));
    case linux_mmap:
        a[2] = (a[2] & ~strong_memory) | strong();
        if (a[3] & below_2_gb && !(a[3] & (fixed | fixed_no_replace)))
            return map_low(a);
        if (a[3] & (fixed | fixed_no_replace) && of_the_engine(a[0], a[1]))
            return no_memory;
        if (a[3] & fixed)
            keep_code(a[0], a[1]);
        break;
    case linux_mprotect:
        if (of_the_engine(a[0], a[1]))
            return no_memory;
        if (a[2] & may_write)
            keep_code(a[0], a[1]);
        a[2] = (a[2] & ~strong_memory) | strong();
        break;
    case linux_munmap:
        if (of_the_engine(a[0], a[1]))
            return bad_argument;
        break;
    case linux_mremap:
        if (of_the_engine(a[0], a[1]) || (a[3] & move_fixed && of_the_engine(a[4], a[2])))
            return bad_argument;
        break;
    }
    return system_call(number, a[0], a[1], a[2], a[3], a[4], a[5]);
}

}  // namespace p18
