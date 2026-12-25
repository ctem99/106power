// The guest's code while the program runs: which region goes with an address, one of the translator's or one that the JIT makes
// now, and what becomes of regions when the code they were made of changes.
//
// A page with code of regions that can be entered is one the host does not let the program write, whatever rights the guest has
// there. A store then faults: the regions of that page are dropped, the page gets its right back, and the store is made again.
// The next region made of it takes the right away once more. Two kinds of pages stay writable, and their regions compare their
// bytes when they are entered (jit.h `watched`): shared memory, which may be written at another address or by another program,
// and pages that were written often.
//
// Several threads: all of this is done with the lock held (threads.cpp). A region of the JIT that is dropped may go on in another
// thread until it leaves it, as x86 lets a processor go on in old code until it does what makes it look again (cpuid ends a
// region); the jumps to it are led away at once. The translator's regions hold loops and come back to their frames, and their
// first instruction is none that may be changed while others run it: all threads are stopped and leave such code first.
#include "../jit/jit.h"
#include "../order.h"
#include "../routines/sse_fp.h"
#include "runtime.h"

namespace p18 {

const u8 *report_file;
u64 rights_age;

static jit engine;
static bool jit_ready, jit_alone;
static u64 unit;                                      // the host's page, by which rights go

constexpr u64 area_bytes = 32 << 20, table_bytes = 16 << 20;
constexpr u32 most_changes = 32;                      // after so many a page stays writable

// ---- pages with code: a table by the number of the page, open to all sides

struct code_page {
    u64 number;                                       // the address / unit; 0: the place is free. No program has code in page 0
    u32 changes;
    bool live;                                        // it has regions of the JIT that do not look for changes themselves
    bool guarded;                                     // the guest may write it, and the host does not let it
};
static code_page *code_pages;
static u64 code_places, code_page_count, guarded_pages;

static code_page *find_page(u64 number) {
    for (u64 k = number * 0x9E3779B97F4A7C15 >> 20; code_places; k++) {
        code_page &p = code_pages[k & (code_places - 1)];
        if (p.number == number)
            return &p;
        if (!p.number)
            break;
    }
    return nullptr;
}

static code_page &page_of(u64 number) {
    if (code_page *p = find_page(number))
        return *p;
    if (code_page_count * 2 >= code_places) {
        code_page *const old = code_pages;
        const u64 old_places = code_places;
        code_places = old ? 2 * old_places : 1024;
        code_pages = reinterpret_cast<code_page *>(system_memory(code_places * sizeof(code_page)));
        if (!code_pages)
            (say() << "no memory for the list of the program's code, " << code_places << " entries").end();
        for (u64 n = 0; n < old_places; n++)
            if (old[n].number) {
                u64 k = old[n].number * 0x9E3779B97F4A7C15 >> 20;
                while (code_pages[k & (code_places - 1)].number)
                    k++;
                code_pages[k & (code_places - 1)] = old[n];
            }
        if (old)
            system_call(linux_munmap, reinterpret_cast<u64>(old), old_places * sizeof(code_page));
    }
    code_page_count++;
    u64 k = number * 0x9E3779B97F4A7C15 >> 20;
    while (code_pages[k & (code_places - 1)].number)
        k++;
    code_page &p = code_pages[k & (code_places - 1)];
    p = {number, 0, false, false};
    return p;
}

static bool strong_order() { return program.order == u64(order::sao); }

static bool guest_writes(u64 at) {                    // anywhere on the host's page
    at &= -unit;
    for (u64 k = 0; k < unit; k += guest_page)
        if (const area *a = area_at(at + k); a && a->rights & may_write)
            return true;
    return false;
}

// The host may refuse to take the right away: it keeps a list of places with the same rights, whose length has a limit. Then the
// page is one that was written often.
// So it is where another thread's system call writes, which would fail, and where one has a locked instruction across 16 bytes,
// which may not stop half way. The call has said so with the lock held. The instruction says so without it and tests the right
// after (routines/locked.cpp): so here the right is taken first, and given back when there is one.
static bool guard(code_page &p) {
    const u64 from = p.number * unit, to = from + unit;
    bool written = false;
    for (const thread *t = several ? threads : nullptr; t; t = t->next)
        written |= __atomic_load_n(&t->writes_to, __ATOMIC_RELAXED) > from && t->writes_from < to;
    p.guarded = !written && system_protect(from, unit, false, strong_order());
    if (several && p.guarded) {
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        for (const thread *t = threads; t; t = t->next) {
            const u64 at = __atomic_load_n(&t->guest.scratch[2], __ATOMIC_RELAXED);
            written |= at && at < to && at + 8 > from;
        }
        if (written && !system_protect(from, unit, true, strong_order()))
            (say() << "the program's code at " << hex{from} << " cannot be written").end();
        p.guarded = !written;
    }
    rights_age++;
    p.guarded ? void(guarded_pages++) : void(p.changes = most_changes);
    p.live = p.guarded;
    return p.guarded;
}

static void open_page(code_page &p) {
    if (!system_protect(p.number * unit, unit, true, strong_order()))
        (say() << "the program's code at " << hex{p.number * unit} << " cannot be written").end();
    p.guarded = false;
    guarded_pages--;
    rights_age++;
}

// ---- the translator's regions

static u64 *gone;                                     // a bit for each: its code has changed. 0: none has
static u64 gone_count;

static u64 region_address(u64 number) { return kept_entries ? kept_entries[number].guest : program.region[number].address; }
static region region_code(u64 number) {
    return kept_entries ? reinterpret_cast<region>(kept_base + kept_entries[number].code) : program.region[number].code;
}
static bool is_gone(u64 number) { return gone && gone[number / 64] >> number % 64 & 1; }

// The number of the first of `count` that lies at the address or behind it.
template <class F> static u64 first_from(u64 address, u64 count, F address_of) {
    u64 low = 0, high = count;
    while (low < high) {
        const u64 middle = (low + high) / 2;
        if (address_of(middle) < address)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

static u64 first_code_page(u64 address) {
    return jit_alone ? program.pages : first_from(address, program.pages, [](u64 n) { return program.page[n].address; });
}

// An empty entry has the address of another place. The thread itself may be reading it.
static void forget_address(void *, u64 address) {
    for (thread *t = threads; t; t = t->next)
        if (u64 &whose = t->table[address % lookup_entries].address; __atomic_load_n(&whose, __ATOMIC_RELAXED) == address)
            __atomic_store_n(&whose, address + 1, __ATOMIC_RELAXED);
}

// One instruction of the host, a branch, is put into the engine's own code. Power ISA 2.07B Book II 1.9.1: it may be, while
// others run that code, if there was a branch or a nop before; there is not, so the others are stopped.
static void put_branch(u32 *at, u32 *to) {
    const u64 page = reinterpret_cast<u64>(at) & -unit;
    if (!system_run(page, unit, true))
        (say() << "the engine's code at " << hex{page} << " cannot be changed").end();
    __atomic_store_n(at, 0x48000000 | (u32(to - at) << 2 & 0x03FFFFFC), __ATOMIC_RELAXED);
    asm volatile("dcbst 0,%0\n\tsync\n\ticbi 0,%0\n\tsync\n\tisync" : : "r"(at) : "memory");
    system_run(page, unit);
}

// Calls by its name come to its first instruction, or in ELFv2 to the third when the first two make r2. The others are stopped.
static void drop_translated(u64 number) {
    if (is_gone(number))
        return;
    if (!gone && !(gone = reinterpret_cast<u64 *>(system_memory((program.regions / 64 + 1) * 8))))
        (say() << "no memory for the list of the regions that are gone").end();
    gone[number / 64] |= u64{1} << number % 64;
    gone_count++;
    current().leaves = true;
    const u64 address = region_address(number);
    forget_address(nullptr, address);
#if _CALL_ELF == 2
    u32 *const begin = reinterpret_cast<u32 *>(region_code(number));
#else
    u32 *const begin = *reinterpret_cast<u32 *const *>(region_code(number));
#endif
    u32 word[most_gone_words];
    const u32 words = gone_code(address, word);
    for (u32 k = 0; k < words; k++)
        if (begin[k - s64{words}] != word[k])
            (say() << "the region of " << hex{address} << " does not have before it what gives its address back").end();
    put_branch(begin, begin - words);
    if (begin[1] >> 16 == 0x3842)                     // addis 2,12,x; addi 2,2,y
        put_branch(begin + 2, begin - words);
}

static bool has_translated(u64 from, u64 to) {
    for (u64 n = first_code_page(from); n < program.pages && program.page[n].address < to; n++)
        for (u64 k = 0; k < program.page[n].count; k++)
            if (!is_gone(program.page_region[program.page[n].first + k]))
                return true;
    return false;
}

// ---- what the JIT asks (jit.h jit_guest)

static const u8 *guest_bytes(void *, u64 address, u32 *available) {
    const area *a = area_at(address);
    if (!a || !(a->rights & may_run))
        return nullptr;
    *available = a->to - address < 4096 ? u32(a->to - address) : 4096;
    return reinterpret_cast<const u8 *>(address);
}

static watched way_of(u64 address) {
    const area *a = area_at(address);
    if (a && a->shared)
        return watched::at_entry;
    const code_page *p = find_page(address / unit);
    return p && p->changes >= most_changes ? watched::at_stores : watched::no;
}

// Of the pages it may be made of, the one with more changes says how it is to be.
static watched watch_region(void *, u64 address) {
    const watched first = way_of(address), last = way_of(address + most_region_bytes);
    return first > last ? first : last;
}

static bool guard_code(void *, u64 from, u64 to) {
    bool all = true;
    for (u64 at = from; at < to; at = (at & -unit) + unit) {
        if (!area_at(at))
            continue;
        code_page &p = page_of(at / unit);
        p.live = true;
        all &= p.guarded || !guest_writes(at) || (way_of(at) == watched::no && guard(p));
    }
    return all;
}

static void start_jit() {
    jit_options o;
    o.accesses = order(program.order);
    o.count = report_file;
    const u64 code = system_code_memory(area_bytes), tables = system_memory(table_bytes);
    if (!code || !tables ||
        !jit_start(&engine, o, host(), {reinterpret_cast<void *>(code), area_bytes, reinterpret_cast<void *>(tables), table_bytes},
                   {guest_bytes, nullptr, watch_region, guard_code, forget_address}))
        (say() << "no memory for the JIT, " << area_bytes + table_bytes << " bytes").end();
    engine.several = several;
    jit_ready = true;
}

extern "C" u64 p18_jit_changed(state *s, u64 address) {
    lock();
    jit_forget(&engine, address);
    unlock();
    if (current().leaves)
        p18_drop_stack(s, address);
    return address;
}

void more_threads(bool more) {
    engine.several = more;
    if (jit_ready && !more) {                         // nobody is left to wait for
        jit_turn(&engine);
        jit_link(&engine);
    }
}

// Every thread has made an isync since the last jit_turn, or will before it runs code again.
void all_passed() {
    if (!jit_ready)
        return;
    jit_link(&engine);
    if (!engine.waiting)
        return;
    jit_turn(&engine);                                // regions made meanwhile
    stopping ? jit_link(&engine) : ask_others();
}

// ---- which region goes with an address

// The translator's need no lock: where one is dropped, all threads are away from here.
static region translated_at(u64 address) {
    if (jit_alone)
        return nullptr;
    const u64 n = first_from(address, program.regions, region_address);
    return n < program.regions && region_address(n) == address && !is_gone(n) ? region_code(n) : nullptr;
}

region code_at(state *s, u64 address, bool one_instruction) {
    lookup_entry &entry = current().table[address % lookup_entries];
    if (!one_instruction)
        if (const region code = translated_at(address)) {
            entry = {address, code};
            return code;
        }
    lock();
    const area *a = area_at(address);
    if (!a || !(a->rights & may_run))
        (say() << "the program goes to " << hex{address} << (a ? ", which it has no right to run" : ", where nothing is")).end();
    if (!jit_ready)
        start_jit();
    const bool usual = (s->mxcsr & mxcsr_mode) == mxcsr_ordinary;
    const region code = one_instruction ? jit_once(&engine, address, usual) : jit_find(&engine, address, usual);
    if (code && !one_instruction)
        entry = {address, code};
    if (!code) {                                      // it is full. All of its code goes, so no thread may return into it
        const others_stopped now;
        for (thread *t = threads; t; t = t->next)
            for (u64 k = 0; k < lookup_entries; k++)
                if (t->table[k].address)              // memory that was never written stays so: 0 is an address of another place too
                    t->table[k].address = k + 1;
        jit_empty(&engine);
    } else if (engine.waiting && !others_asked()) {
        jit_turn(&engine);
        ask_others();
    }
    unlock();
    return code;
}

extern "C" region p18_find(state *s, u64 address) {
    const region code = code_at(s, address, false);
    if (!code || current().leaves)
        p18_drop_stack(s, address);
    return code;
}

// ---- changes

// Calls `each` for the pages of the table in from..to, by address when they are few enough to be asked one by one.
template <class F> static void for_pages(u64 from, u64 to, F each) {
    const u64 first = from / unit, end = (to - 1) / unit + 1;
    if (end - first <= code_places) {
        for (u64 n = first; n < end; n++)
            if (code_page *p = find_page(n))
                each(*p);
    } else {
        for (u64 k = 0; k < code_places; k++)
            if (code_pages[k].number - first < end - first)
                each(code_pages[k]);
    }
}

void code_changes(u64 from, u64 to) {
    if (from >= to)
        return;
    from &= -unit;                                    // the right to write is given back by whole pages
    to = (to + unit - 1) & -unit;
    if (has_translated(from, to)) {
        const others_stopped now;
        for (u64 n = first_code_page(from); n < program.pages && program.page[n].address < to; n++)
            for (u64 k = 0; k < program.page[n].count; k++)
                drop_translated(program.page_region[program.page[n].first + k]);
    }
    if (jit_ready)
        jit_drop(&engine, from, to);
    asm volatile("sync" : : : "memory");              // before anybody writes there: who sees that finds no old region
    for_pages(from, to, [](code_page &p) {
        p.live = false;
        if (p.guarded)
            open_page(p);
    });
}

void rights_changed(u64 from, u64 to) {
    if (from >= to)
        return;
    for (u64 n = first_code_page(from); n < program.pages && program.page[n].address < to; n++)
        if (guest_writes(program.page[n].address) && has_translated(program.page[n].address, program.page[n].address + 1))
            page_of(program.page[n].address / unit).live = true;
    for_pages(from, to, [](code_page &p) {
        if (p.guarded) {
            p.guarded = false;
            guarded_pages--;
        }
        if (p.live && guest_writes(p.number * unit) && !guard(p))
            code_changes(p.number * unit, (p.number + 1) * unit);
    });
}

// Until the call is over no page of these is guarded again (writes_from, writes_to; p18_syscall ends that).
void going_to_write(u64 at, u64 bytes) {
    if (!bytes || at + bytes < at)
        return;
    const held all;
    if (several) {
        thread &t = current();
        t.writes_from = t.writes_to && t.writes_from < at ? t.writes_from : at;
        __atomic_store_n(&t.writes_to, t.writes_to > at + bytes ? t.writes_to : at + bytes, __ATOMIC_RELAXED);
    }
    if (!guarded_pages)
        return;
    u64 first = 0, end = 0;
    for_pages(at, at + bytes, [&](const code_page &p) {
        if (!p.guarded)
            return;
        first = end && first < p.number ? first : p.number;
        end = end > p.number ? end : p.number + 1;
    });
    if (end)
        code_changes(first * unit, end * unit);
}

void never_guard(u64 at) {
    code_changes(at, at + 1);
    if (code_page *p = find_page(at / unit))
        p->changes = most_changes;
}

// ---- faults

// The fault map of the translator's code (lift/memory.cpp) and of the routines: the guest's instruction, 0 when state.rip has
// it, and which guest values are in which of the host's registers: u8 kind, u8 n, n pairs.
extern "C" {
[[gnu::weak]] extern const u8 __start_p18map[], __stop_p18map[];
extern const char p18_take_vectors[];
}

struct mapped {
    u64 guest;                                        // of a poll how far away the region leaves
    const u8 *values;                                 // null: no guest access is there. The first byte: 1 for a poll
};

template <class T> static T number_at(const u8 *p) {
    T v;
    __builtin_memcpy(&v, p, sizeof v);
    return v;
}

static mapped map_of(u64 pc) {
    if (pc - kept_base < kept_end - kept_base && kept_end) {
        const u64 offset = pc - kept_base, n = first_from(offset, kept_fault_count, [](u64 k) { return u64{kept_faults[k].code}; });
        if (n == kept_fault_count || kept_faults[n].code != offset)
            return {};
        return {kept_faults[n].guest, kept_values + kept_faults[n].values};
    }
    for (const u8 *at = __start_p18map; at < __stop_p18map; at = reinterpret_cast<const u8 *>((reinterpret_cast<u64>(at) + 14 + 2 * at[13] + 3) & -4ull))
        if (reinterpret_cast<u64>(at) + u64(s64{number_at<int>(at)}) == pc)
            return {number_at<u64>(at + 4), at + 12};
    return {};
}

// For values in vector registers. The program goes on in p18_take_vectors with all registers as they were at the fault, but
// r1 to r3; what a signal's frame has of them is laid out in another way by each kernel.

asm(R"(
	.text
	.balign 16
	.globl p18_take_vectors
p18_take_vectors:
	li 4,0
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63
	stxvd2x \n,4,3
	addi 4,4,16
	.endr
	bl p18_vectors_taken
	nop
	trap
)");

extern "C" [[noreturn, gnu::used]] void p18_vectors_taken() {
    thread &t = current();
    for (u32 k = 0; k < t.vector_values[1]; k++) {
        const u8 *pair = t.vector_values + 2 + 2 * k;
        if (pair[0] >= 32) {
            t.guest.xmm[pair[0] - 32][0] = t.vectors[pair[1]][0];       // the low half is on the left
            t.guest.xmm[pair[0] - 32][1] = t.vectors[pair[1]][1];
        }
    }
    p18_drop_stack(&t.guest, t.guest.rip);
}

static bool near(u64 rip, u64 page) { return rip + most_region_bytes > page && rip < page + unit + most_region_bytes; }

// The guest's state before the instruction that faulted.
struct before {
    bool known;
    bool in_jit;
    mapped map;                                       // of other code
    state exact;                                      // of the JIT's: all but the XMM registers, which are in the block
};

static void look_before(before &b, const system_fault &f, const state &guest) {
    b.map = {};
    b.in_jit = jit_ready && jit_has(&engine, f.pc);
    if (b.in_jit) {
        b.exact = guest;
        b.known = jit_fault(&engine, f.pc, f.registers, &b.exact);
    } else {
        b.map = map_of(f.pc);
        b.known = b.map.values != nullptr;
    }
}

// The thread goes on from that state with its host stack dropped.
static void leave_from(system_fault &f, const before &b, thread &t) {
    state &guest = t.guest;
    if (!b.in_jit && b.map.values[0] == 1) {          // the region has a way out of its own (lift/frame.cpp, poll)
        f.pc += b.map.guest;
        return;
    }
    bool of_vectors = false;
    if (b.in_jit) {
        guest = b.exact;
    } else {
        if (b.map.guest)
            guest.rip = b.map.guest;
        for (u32 k = 0; k < b.map.values[1]; k++) {
            const u8 *pair = b.map.values + 2 + 2 * k;
            if (pair[0] < 16)
                guest.gpr[pair[0]] = f.registers[pair[1]];
            else if (pair[0] < 32)
                (&guest.flag_kind)[pair[0] - 16] = f.registers[pair[1]];
            else
                of_vectors = true;
        }
    }
    guest.scratch[2] = 0;                             // of a locked instruction that has done nothing yet
    asm volatile("mr %0,2" : "=r"(f.registers[2]));
    f.registers[1] = guest.scratch[0] - 128;
    *reinterpret_cast<u64 *>(f.registers[1]) = 0;
    if (of_vectors) {
        t.vector_values = b.map.values;
        f.registers[3] = reinterpret_cast<u64>(t.vectors);
        f.pc = reinterpret_cast<u64>(p18_take_vectors);
        return;
    }
    f.registers[3] = reinterpret_cast<u64>(&guest);
    f.registers[4] = guest.rip;
#if _CALL_ELF == 2
    f.pc = f.registers[12] = reinterpret_cast<u64>(p18_drop_stack);
#else
    f.pc = *reinterpret_cast<const u64 *>(p18_drop_stack);
#endif
}

// Another thread may have changed the rights since: then the access is made again, but no second time when nothing has changed.
static bool is_stale(thread &t, u64 address) {
    const area *a = area_at(address);
    if (!several || !a || !a->rights || (t.stale_fault == address && t.stale_age == rights_age))
        return false;
    t.stale_fault = address;
    t.stale_age = rights_age;
    return true;
}

// A store into a guarded page: everything made of it goes, and the store is made again. If the region that stores may be made of
// that page itself the guest goes on from the state before the instruction instead: that instruction alone, and then whatever
// region belongs behind it. It goes on from there too when it has to leave the regions on its host stack, after this or a stop
// by another thread; so a read of the poll page comes here.
bool on_fault(system_fault &f) {
    if (f.sent)
        return guest_fault(f);
    thread &t = current();
    if (!t.guest.scratch[3]) {
        t.tries = 0;
    } else if (t.tries++ < 100000) {                  // between the bytes of a locked instruction: `guard` gives the right back at once
        system_call(linux_sched_yield);
        return true;
    }
    before b;                                         // now, since the JIT's tables may be other ones once this has waited for the lock
    look_before(b, f, t.guest);
    bool alone = false, opened = false;
    lock();
    if (f.address - t.guest.poll_page >= unit) {
        code_page *const p = find_page(f.address / unit);
        opened = p && p->guarded && guest_writes(f.address);
        if (opened) {
            p->changes++;
            const u64 page = f.address & -unit;
            code_changes(page, page + unit);
            // the translator's regions go on if none is gone; but the JIT's may have called a routine
            const bool in_kept = f.pc - kept_base < kept_end - kept_base && kept_end;
            alone = b.in_jit ? near(b.exact.rip, page) : !in_kept && !b.map.guest && near(t.guest.rip, page);
        } else if (!is_stale(t, f.address)) {
            unlock();
            return guest_fault(f);
        }
    }
    unlock();
    if (!b.known || !(alone || t.leaves))
        return true;                                  // also the runtime itself in a system call, whose end sees to `leaves`
    leave_from(f, b, t);
    t.guest.scratch[1] = opened;                      // p18_run: one instruction first
    return true;
}

// ----

void start_code(u64 host_page, bool alone) {
    unit = host_page;
    jit_alone = alone;
    start_faults(system_catch_faults(on_fault));
    for (u64 n = first_code_page(0); n < program.pages; n++)            // where the program may write its own code
        if (guest_writes(program.page[n].address))
            rights_changed(program.page[n].address, program.page[n].address + guest_page);
}

void report_code() {
    if (!report_file)
        return;
    enum : u64 { write_only = 1, create = 0x40, append = 0x400, close_on_exec = 0x80000 };
    const s64 file = system_call(linux_open, reinterpret_cast<u64>(report_file), write_only | create | append | close_on_exec, 0644);
    if (file < 0)
        return;
    u32 often = 0;
    for (u64 k = 0; k < code_places; k++)
        often += code_pages[k].number && code_pages[k].changes >= most_changes;
    (message() << "p18: the JIT made " << engine.count.made << " regions, entered " << (jit_ready ? jit_entered(&engine) : 0) << " times; dropped "
               << engine.count.dropped << ", found the same again " << engine.count.woken << ", emptied " << engine.count.emptied
               << " times; pages written often " << u64{often} << "; of the translator's " << program.regions << " regions gone " << gone_count
               << "; jumps linked for several threads " << engine.count.linked << ", threads stopped " << stops << " times")
        .write(u64(file));
    system_call(linux_close, u64(file));
}

}  // namespace p18
