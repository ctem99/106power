// The guest's memory after its start: the program break, the system calls that map, and what the guest may do where. Guest
// addresses are host addresses, so the host does what is asked, but for what belongs to the engine. It can do so only with
// pages of the guest's size. The host gives fewer rights than the guest has where a page holds code (code.cpp).
#include "runtime.h"

#include "../order.h"

namespace p18 {

extern "C" {
extern const char __executable_start[], _end[];       // the engine and the regions, as the linker laid them out
order p18_order;                                      // of the program, for the runtime's copies of the routines (routines/routine.h)
}

static u64 page, break_start, break_now;

enum : u64 { private_memory = 2, map_kind = 0xF, fixed = 0x10, anonymous = 0x20, below_2_gb = 0x40, not_reserved = 0x4000, fixed_no_replace = 0x100000 };
enum : u64 { may_move = 1, move_fixed = 2, stays_mapped = 4 };        // linux/mman.h: MREMAP_

static u64 page_up(u64 at) { return (at + guest_page - 1) & -guest_page; }
static u64 strong() { return program.order == u64(order::sao) ? strong_memory : 0; }

// ---- what is where: by address, no two overlapping, and none like its neighbour

static area *areas;
static u64 area_count, area_room;

static u64 first_area(u64 at) {                       // the number of the first one that ends behind the address
    u64 low = 0, high = area_count;
    while (low < high) {
        const u64 middle = (low + high) / 2;
        if (areas[middle].to <= at)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

const area *area_at(u64 at) {
    const u64 n = first_area(at);
    return n < area_count && areas[n].from <= at ? &areas[n] : nullptr;
}

// From now on `put` lies in from..to, or nothing.
static void change_areas(u64 from, u64 to, const area *put) {
    if (from >= to)
        return;
    u64 n = first_area(from), m = n, count = 0;
    area piece[5];
    if (n && areas[n - 1].to == from)
        piece[count++] = areas[--n];
    if (m < area_count && areas[m].from < from) {
        piece[count] = areas[m];
        piece[count++].to = from;
    }
    if (put)
        piece[count++] = *put;
    for (; m < area_count && areas[m].from <= to; m++)
        if (areas[m].to > to) {                       // the last one, which may begin just behind
            piece[count] = areas[m];
            piece[count++].from = to;
        }
    u64 kept = 0;
    for (u64 k = 0; k < count; k++)
        if (kept && piece[kept - 1].to == piece[k].from && piece[kept - 1].rights == piece[k].rights && piece[kept - 1].shared == piece[k].shared)
            piece[kept - 1].to = piece[k].to;
        else
            piece[kept++] = piece[k];
    const u64 after = area_count - m;
    if (n + kept + after > area_room) {
        const u64 room = area_room ? 2 * area_room : 512;
        area *const larger = reinterpret_cast<area *>(system_memory(room * sizeof(area)));
        if (!larger)
            (say() << "no memory for the list of the program's memory, " << room << " entries").end();
        for (u64 k = 0; k < area_count; k++)
            larger[k] = areas[k];
        if (areas)
            system_call(linux_munmap, reinterpret_cast<u64>(areas), area_room * sizeof(area));
        areas = larger;
        area_room = room;
    }
    if (n + kept < m)
        for (u64 k = 0; k < after; k++)
            areas[n + kept + k] = areas[m + k];
    else if (n + kept > m)
        for (u64 k = after; k--;)
            areas[n + kept + k] = areas[m + k];
    for (u64 k = 0; k < kept; k++)
        areas[n + k] = piece[k];
    area_count = n + kept + after;
}

void note_area(u64 from, u64 to, u64 rights, bool shared) {
    const area put = {from, to, rights & 7, shared};
    change_areas(from, to, &put);
}

// ----

void start_memory(u64 host_page, u64 program_end) {
    page = host_page;
    p18_order = order(program.order);
    break_start = break_now = (program_end + host_page - 1) & -host_page;      // Linux fs/binfmt_elf.c:1330
}

static bool of_the_engine(u64 at, u64 size) {
    return at + size < at || (at < reinterpret_cast<u64>(_end) && reinterpret_cast<u64>(__executable_start) < at + size) ||
           (at < kept_end && kept_base < at + size);
}

// Linux mm/mmap.c, brk: the break stays where it is when it cannot be moved
static u64 move_break(u64 to) {
    if (to < break_start || to > guest_program_end)
        return break_now;
    const u64 from = page_up(break_now), end = page_up(to);
    if (end > from) {
        const u64 kind = private_memory | anonymous | fixed_no_replace;
        const s64 r = system_call(linux_mmap, from, end - from, may_read | may_write | strong(), kind, u64(-1), 0);
        if (u64(r) != from) {
            if (r > 0)
                system_call(linux_munmap, u64(r), end - from);
            return break_now;
        }
        note_area(from, end, may_read | may_write, false);
    } else if (end < from) {
        code_changes(end, from);
        system_call(linux_munmap, end, from - end);
        change_areas(end, from, nullptr);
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

static bool failed(s64 r) { return r < 0 && r >= -4095; }

static s64 map(u64 (&a)[6]) {
    const u64 rights = a[2] & 7, size = page_up(a[1]);
    const bool shared = (a[3] & map_kind) != private_memory, placed = a[3] & (fixed | fixed_no_replace);
    a[2] = (a[2] & ~strong_memory) | strong();
    if (placed && of_the_engine(a[0], size))
        return no_memory;
    if (a[3] & fixed && !(a[3] & fixed_no_replace))
        code_changes(a[0], a[0] + size);
    const s64 r = a[3] & below_2_gb && !placed ? map_low(a) : system_call(linux_mmap, a[0], a[1], a[2], a[3], a[4], a[5]);
    if (!failed(r))
        note_area(u64(r), u64(r) + size, rights, shared);
    return r;
}

// Piece by piece, as the pieces before one that is refused have the new rights then.
static s64 protect(u64 at, u64 size, u64 rights) {
    if (of_the_engine(at, size))
        return no_memory;
    if (at % guest_page || (rights & ~7ull))              // others than read, write and run: the host says what it thinks of them
        return system_call(linux_mprotect, at, size, rights | strong());
    for (const u64 end = at + page_up(size); at < end;) {
        const area *const a = area_at(at);
        if (!a)
            return no_memory;
        const area here = *a;
        const u64 to = here.to < end ? here.to : end;
        const bool runs = (rights & may_run) != 0;
        if (!runs)
            code_changes(at, to);
        const s64 r = system_call(linux_mprotect, at, to - at, rights | strong());
        if (r < 0)
            return r;
        note_area(at, to, rights, here.shared);
        if (runs)
            rights_changed(at, to);
        at = to;
    }
    return 0;
}

static s64 move(u64 (&a)[6]) {
    const u64 old = page_up(a[1]), size = page_up(a[2]);
    if (of_the_engine(a[0], old) || (a[3] & move_fixed && of_the_engine(a[4], size)))
        return bad_argument;
    const area *const known = area_at(a[0]);
    const area before = known ? *known : area{};
    code_changes(a[0], a[0] + old);
    if (a[3] & move_fixed)
        code_changes(a[4], a[4] + size);
    const s64 r = system_call(linux_mremap, a[0], a[1], a[2], a[3], a[4]);
    if (!failed(r) && known) {
        if (!(a[3] & stays_mapped))
            change_areas(a[0], a[0] + old, nullptr);
        note_area(u64(r), u64(r) + size, before.rights, before.shared);
    }
    return r;
}

s64 memory_call(u64 number, u64 (&a)[6]) {
    const held all;
    rights_age++;
    if (number == linux_madvise) {
        code_changes(a[0], a[0] + a[1]);
        return system_call(number, a[0], a[1], a[2]);
    }
    if (page != guest_page)
        refuse("for memory by pages of 4096 bytes, which this host does not have,");
    switch (number) {
    case linux_brk: return s64(move_break(a[0]));
    case linux_mmap: return map(a);
    case linux_mprotect: return protect(a[0], a[1], a[2]);
    case linux_mremap: return move(a);
    }
    if (of_the_engine(a[0], a[1]))                        // munmap
        return bad_argument;
    const u64 end = a[0] + page_up(a[1]);
    if (!(a[0] % guest_page))
        code_changes(a[0], end);
    const s64 r = system_call(linux_munmap, a[0], a[1]);
    if (r == 0)
        change_areas(a[0], end, nullptr);
    return r;
}

}  // namespace p18
