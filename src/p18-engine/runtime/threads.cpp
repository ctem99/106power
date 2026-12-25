// The guest's threads. Each is one of the system's, with a state block, a host stack, a lookup table and a poll page of its own.
//
// What they share of the engine is under one lock. A thread that waits for it, or in the system, is `away`: it says so first and
// asks when it comes back whether the others are to be stopped. Who holds the lock stops the others by taking away the read right
// of their poll pages: code of the guest's reads there before each jump that may close a loop and at each call, so every thread
// faults soon, and waits for the lock in the handler. No signal is sent, so no system call of the guest's is broken off. Where
// all are away, regions may be changed, dropped or written over that any of them was in; each then drops its host stack before
// it goes on (thread::leaves), as its frames may be of such regions.
//
// New code asks less: that each thread makes an isync before it runs it (Power ISA 2.07B Book II 1.9). unlock and come_back do.
// So that jumps of older regions can be led to a new one, the threads that are not away are asked to pass the lock, by their
// poll pages too, and nobody waits (ask_others).
#include "runtime.h"

#include "../routines/routine.h"

namespace p18 {

// Not load and store of routine.h: a fault in those begins the instruction anew, which a system call may not do.
template <class T> static T from_guest(u64 at) { return turned(*reinterpret_cast<const T *>(at)); }
template <class T> static void to_guest(u64 at, T value) { *reinterpret_cast<T *>(at) = turned(value); }

extern "C" {
extern u32 p18_across;
void p18_mxcsr_enter(const state *);
u64 p18_mxcsr_leave(const state *);
}

thread *threads;
bool several;
u32 stopping;
u64 stops;
static u32 taken;                                     // the lock: 1, or 2 when somebody may wait for it
static u32 asked;                                     // so many threads are `behind`

constexpr u64 later_stack = 1 << 20;                  // of all but the first thread; when it is full it is dropped (state::host_stack_limit)
constexpr u64 host_stack_reserve = 64 << 10;          // for the runtime, the routines and a signal's frame

static void full_barrier() { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
static void drop_prefetched() { asm volatile("isync" : : : "memory"); }

// ---- the lock

static void set_away(thread &t) {
    __atomic_store_n(&t.away, 1, __ATOMIC_RELEASE);
    full_barrier();                                   // either this sees `stopping` or who stops sees `away`
    if (__atomic_load_n(&stopping, __ATOMIC_RELAXED))
        system_wake(&t.away, 1);
}

static void show_poll_page(thread &t, bool shown) {
    if (t.hidden != shown)
        return;
    if (!system_hide(t.guest.poll_page, t.memory + t.size - t.guest.poll_page, !shown))
        (say() << "a thread's poll page cannot be changed").end();
    t.hidden = !shown;
}

void lock() {
    if (!several)
        return;
    thread &t = current();
    u32 free = 0;
    if (!__atomic_compare_exchange_n(&taken, &free, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        set_away(t);
        while (__atomic_exchange_n(&taken, 2, __ATOMIC_ACQUIRE))
            system_wait(&taken, 2);
        __atomic_store_n(&t.away, 0, __ATOMIC_RELAXED);        // nobody else stops threads now
    }
    if (t.behind) {
        t.behind = false;
        show_poll_page(t, true);
        if (!--asked)
            all_passed();
    }
}

void unlock() {
    if (!several)
        return;
    if (__atomic_exchange_n(&taken, 0, __ATOMIC_RELEASE) == 2)
        system_wake(&taken, 1);
    drop_prefetched();
}

void go_away() {
    if (!several)
        return;
    thread &t = current();
    for (;;) {
        set_away(t);
        if (!__atomic_load_n(&t.behind, __ATOMIC_RELAXED))
            return;
        lock();                                       // else those who asked would wait until it is back
        unlock();
    }
}

void come_back() {
    if (!several)
        return;
    thread &t = current();
    __atomic_store_n(&t.away, 0, __ATOMIC_RELAXED);
    full_barrier();
    if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) {
        lock();
        unlock();
    }
    drop_prefetched();
}

s64 waiting_call(u64 number, const u64 (&a)[6]) {
    go_away();
    const s64 r = system_call(number, a[0], a[1], a[2], a[3], a[4], a[5]);
    come_back();
    return r;
}

// ---- stopping the others

template <class F> static void for_others(F each) {
    for (thread *t = threads; t; t = t->next)
        if (t != &current())
            each(*t);
}

others_stopped::others_stopped() : mine(several && !stopping) {
    if (!mine)
        return;
    stops++;
    __atomic_store_n(&stopping, 1, __ATOMIC_RELAXED);
    full_barrier();
    for_others([](thread &t) {
        if (!__atomic_load_n(&t.away, __ATOMIC_RELAXED))
            show_poll_page(t, false);
    });
    for_others([](thread &t) {
        while (!__atomic_load_n(&t.away, __ATOMIC_ACQUIRE))
            system_wait(&t.away, 0);
        t.leaves = true;
    });
}

others_stopped::~others_stopped() {
    if (!mine)
        return;
    for_others([](thread &t) {                        // each makes an isync before it goes on
        t.behind = false;
        show_poll_page(t, true);
    });
    asked = 0;
    all_passed();
    __atomic_store_n(&stopping, 0, __ATOMIC_RELEASE);
}

bool others_asked() { return asked != 0; }

void ask_others() {
    for_others([](thread &t) {
        __atomic_store_n(&t.behind, true, __ATOMIC_RELAXED);
        full_barrier();                               // either it sees this when it goes away or it is seen to be away
        if (__atomic_load_n(&t.away, __ATOMIC_ACQUIRE)) {
            t.behind = false;
        } else {
            asked++;
            show_poll_page(t, false);
        }
    });
    if (!asked)
        all_passed();
}

// ---- making and ending

thread *new_thread(u64 stack, u64 host_page) {
    const u64 body = (sizeof(thread) + host_page - 1) & -host_page, size = stack + body + host_page, at = system_memory(size);
    if (!at)
        return nullptr;
    thread &t = *reinterpret_cast<thread *>(at + stack);
    t.memory = at;
    t.size = size;
    t.stack_flags = stack_disabled;
    t.table[0].address = 1;                           // an empty entry has an address of another place
    t.guest.lookup = reinterpret_cast<u64>(t.table);
    t.guest.poll_page = at + stack + body;
    t.guest.scratch[0] = at + stack;
    t.guest.host_stack_limit = at + host_stack_reserve;
    return &t;
}

static void take_out(thread &t) {
    for (thread **p = &threads; *p; p = &(*p)->next)
        if (*p == &t) {
            *p = t.next;
            return;
        }
}

static void give_back(const thread &t) { system_call(linux_munmap, t.memory, t.size); }

// linux/sched.h
enum : u64 {
    shares_memory = 0x100, shares_handlers = 0x800, waits_for_child = 0x4000, is_thread = 0x10000, sets_area = 0x80000, tells_parent = 0x100000,
    clears_number = 0x200000, tells_child = 0x1000000,
};

static thread *maker_of(const thread &t) { return reinterpret_cast<thread *>(t.guest.scratch[1]); }

// It writes its number itself: if its maker did, that might come after its end, when the guest waits for a 0 there.
extern "C" void p18_thread_begin(void *own) {
    thread &t = *static_cast<thread *>(own);
    come_back();
    for (u64 at : t.tell)
        if (at)
            to_guest<u32>(at, t.number);
    thread &maker = *maker_of(t);
    t.guest.scratch[1] = 0;
    __atomic_store_n(&maker.started, 1, __ATOMIC_RELEASE);
    system_wake(&maker.started, 1);
    p18_mxcsr_enter(&t.guest);
    p18_drop_stack(&t.guest, t.guest.gpr[1]);         // behind the syscall instruction
}

static s64 make_thread(state *s, u64 flags, u64 stack, u64 parent, u64 child, u64 area) {
    if (!(flags & shares_memory) || !(flags & shares_handlers))
        return bad_argument;                          // Linux kernel/fork.c, copy_process
    thread &me = current();
    const u64 host_page = me.memory + me.size - s->poll_page;
    thread *const t = new_thread(later_stack, host_page);
    if (!t)
        return no_memory;
    if (!several) {
        several = true;
        more_threads(true);
        s->alone = 0;                                 // from now on others see in which order it reads
    }
    const state own = t->guest;
    t->guest = *s;
    t->guest.lookup = own.lookup;
    t->guest.poll_page = own.poll_page;
    t->guest.host_stack_limit = own.host_stack_limit;
    t->guest.scratch[0] = own.scratch[0];
    t->guest.scratch[1] = reinterpret_cast<u64>(&me);
    t->guest.gpr[0] = 0;
    t->guest.mxcsr = p18_mxcsr_leave(s);              // with the exceptions that are in the host's register yet
    if (stack)
        t->guest.gpr[4] = stack;
    if (flags & sets_area)
        t->guest.fs_base = area;
    t->faults_blocked = me.faults_blocked;
    t->clear_number = flags & clears_number ? child : 0;
    t->tell[0] = flags & tells_parent ? parent : 0;
    t->tell[1] = flags & tells_child ? child : 0;
    t->away = 1;
    lock();
    t->next = threads;
    threads = t;
    unlock();
    me.started = 0;
    const s64 r = system_start_thread(flags & ~(sets_area | tells_parent | tells_child | clears_number), t->guest.scratch[0], t, &t->number, t->clear_number);
    if (r < 0) {
        lock();
        take_out(*t);
        unlock();
        give_back(*t);
        return r;
    }
    go_away();
    while (!__atomic_load_n(&me.started, __ATOMIC_ACQUIRE))
        system_wait(&me.started, 0);
    come_back();
    return r;
}

// The process as a copy, with this thread alone. A child that would share its parent's memory until it starts another program
// gets a copy too, and its parent waits as it would have; the lock is held meanwhile, so that the copy has it whole.
static s64 fork(state *s, u64 flags, u64 stack, u64 parent, u64 child, u64 area) {
    if (flags & shares_memory && !(flags & waits_for_child))
        refuse("for a process that shares its memory (clone)");
    lock();
    const s64 r = system_call(linux_clone, flags & ~(shares_memory | sets_area | tells_parent | tells_child), 0, 0, child);
    if (r) {
        unlock();
        if (r > 0 && flags & tells_parent)
            to_guest<u32>(parent, u32(r));
        return r;
    }
    thread &me = current();
    for (thread *t = threads, *next; t; t = next) {
        next = t->next;
        if (t != &me)
            give_back(*t);
    }
    threads = &me;
    me.next = nullptr;
    me.number = u32(system_call(linux_gettid));
    me.behind = false;
    me.clear_number = flags & clears_number ? child : 0;
    me.robust = 0;                                    // kernel/fork.c, copy_process
    show_poll_page(me, true);
    if (several)
        more_threads(false);
    several = false;
    taken = stopping = asked = p18_across = 0;
    if (stack)
        s->gpr[4] = stack;
    if (flags & sets_area)
        s->fs_base = area;
    if (flags & tells_child)
        to_guest<u32>(child, me.number);
    return 0;
}

// Robust locks: a list in the guest's memory of the locks a thread holds, for the kernel to mark when it ends. A big-endian one
// would read it wrongly, so it is done here, as Linux's exit_robust_list and handle_futex_death do (kernel/futex/core.c), when a
// thread or the program ends itself; not when a signal ends it. With the lock held.
constexpr u64 robust_head = 24;                       // linux/futex.h: robust_list_head: the first entry, the distance to the number, one on its way
constexpr u32 most_robust = 2048;                     // ROBUST_LIST_LIMIT

static bool readable(u64 at, u64 bytes) {
    const area *a = area_at(at), *b = area_at(at + bytes - 1);
    return a && b && a->rights && b->rights;
}

static bool guest_number(u64 at, u64 *value) {
    if (!readable(at, 8))
        return false;
    *value = from_guest<u64>(at);
    return true;
}

static bool owner_dies(u64 at, u32 number, bool with_priority, bool on_its_way) {
    enum : u32 { waiters = 0x80000000, owner_died = 0x40000000, owner = 0x3FFFFFFF };
    const area *a = area_at(at);
    if (at % 4 || !a || !(a->rights & may_write))
        return false;
    code_changes(at, at + 4);
    u32 *const lock_at = reinterpret_cast<u32 *>(at);
    for (u32 there = __atomic_load_n(lock_at, __ATOMIC_RELAXED);;) {
        const u32 now = turned(there);
        if ((now & owner) != number) {
            if (on_its_way && !with_priority && (!(now & owner) || !(now & waiters)))
                system_call(linux_futex, at, 1, 1);   // FUTEX_WAKE
            return true;
        }
        if (!__atomic_compare_exchange_n(lock_at, &there, turned((now & waiters) | owner_died), false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
            continue;
        if (!with_priority && now & waiters)
            system_call(linux_futex, at, 1, 1);
        return true;
    }
}

static void give_up_robust(const thread &t) {
    u64 entry, distance, on_its_way;
    if (!t.robust || !guest_number(t.robust, &entry) || !guest_number(t.robust + 8, &distance) || !guest_number(t.robust + 16, &on_its_way))
        return;
    for (u32 n = 0; (entry & ~1ull) != t.robust && n < most_robust; n++) {
        u64 next;
        const bool more = guest_number(entry & ~1ull, &next);         // before the lock is free and the entry somebody else's
        if ((entry & ~1ull) != (on_its_way & ~1ull) && !owner_dies((entry & ~1ull) + distance, t.number, entry & 1, false))
            return;
        if (!more)
            return;
        entry = next;
    }
    if (on_its_way & ~1ull)
        owner_dies((on_its_way & ~1ull) + distance, t.number, on_its_way & 1, true);
}

void end_thread(u64 status) {
    thread &t = current();
    lock();
    give_up_robust(t);
    if (t.clear_number)
        never_guard(t.clear_number);                  // the system writes there when this thread is no more
    take_out(t);
    const bool last = !threads;
    if (last)
        report_code();
    unlock();
    if (last)
        system_exit_thread(status);
    system_exit_thread(status, t.memory, t.size);
}

void end_program(u64 status) {
    lock();
    bool any = false;
    for (thread *t = threads; t; t = t->next) {
        u64 first;
        any |= t->robust && guest_number(t->robust, &first) && first != t->robust;
    }
    if (any) {
        const others_stopped now;
        for (thread *t = threads; t; t = t->next)
            give_up_robust(*t);
    }
    report_code();
    system_exit(status);
}

static s64 robust_list(u64 number, u64 at, u64 size_at) {
    lock();
    thread *t = threads;
    while (t && t->number != u32(number))
        t = t->next;
    const u64 robust = !t && u32(number) ? 0 : (t ? t : &current())->robust;
    unlock();
    if (!t && u32(number))
        return no_such_process;
    to_guest<u64>(size_at, robust_head);
    to_guest<u64>(at, robust);
    return 0;
}

s64 process_call(state *s, u64 number, u64 (&a)[6]) {
    thread &t = current();
    switch (number) {
    case linux_fork: return fork(s, 17, 0, 0, 0, 0);  // SIGCHLD
    case linux_vfork: return fork(s, waits_for_child | 17, 0, 0, 0, 0);
    case linux_clone: return a[0] & is_thread ? make_thread(s, a[0], a[1], a[2], a[3], a[4]) : fork(s, a[0], a[1], a[2], a[3], a[4]);
    case linux_set_tid_address:
        t.clear_number = a[0];
        return system_call(number, a[0]);
    case linux_set_robust_list:
        if (a[1] != robust_head)
            return bad_argument;
        t.robust = a[0];
        return 0;
    default: return robust_list(a[0], a[1], a[2]);
    }
}

// ---- futex: the kernel compares and changes numbers in memory, which lie there in the guest's byte order

// Linux kernel/futex/waitwake.c, futex_atomic_op_inuser and futex_wake_op. The number is changed here and those who wait are woken
// after, which one that comes between the two takes for a wake without a reason.
static s64 change_and_wake(u64 (&a)[6]) {
    const u32 what = u32(a[5]), how = what >> 28 & 7, test = what >> 24 & 15;
    const int operand = int(what << 8) >> 20, with = int(what << 20) >> 20;
    const u32 v = what >> 31 ? 1u << (operand & 31) : u32(operand);            // FUTEX_OP_OPARG_SHIFT
    if (how > 4 || test > 5)
        return no_such_call;
    if (a[4] % 4)
        return bad_argument;
    u32 *const at = reinterpret_cast<u32 *>(a[4]);
    u32 there = __atomic_load_n(at, __ATOMIC_RELAXED), old, next;
    do {
        old = turned(there);
        next = how == 0 ? v : how == 1 ? old + v : how == 2 ? old | v : how == 3 ? old & ~v : old ^ v;
    } while (!__atomic_compare_exchange_n(at, &there, turned(next), false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED));
    const int was = int(old);
    const bool holds = test == 0 ? was == with : test == 1 ? was != with : test == 2 ? was < with : test == 3 ? was >= with : test == 4 ? was <= with : was > with;
    const u64 wake = 1 | (a[1] & 128);                // FUTEX_WAKE, FUTEX_PRIVATE_FLAG
    const s64 first = system_call(linux_futex, a[0], wake, a[2]);
    if (first < 0 || !holds)
        return first;
    const s64 second = system_call(linux_futex, a[4], wake, a[3]);
    return second < 0 ? second : first + second;
}

s64 futex(u64 (&a)[6]) {
    u64 time[2];
    switch (u32(a[1]) & 0x7F) {                       // linux/futex.h: the operation without its two options
    case 0: case 9:                                   // waits while the number is the one given
        a[2] = turned(u32(a[2]));
        if (a[3]) {
            time[0] = from_guest<u64>(a[3]);
            time[1] = from_guest<u64>(a[3] + 8);
            a[3] = reinterpret_cast<u64>(time);
        }
        return waiting_call(linux_futex, a);
    case 4: a[5] = turned(u32(a[5])); break;          // moves those who wait to another number, if the first is the one given
    case 1: case 3: case 10: break;                   // wakes; moves without a test
    case 5: return change_and_wake(a);
    default: return no_such_call;                     // those with priorities, whose numbers the kernel writes: a program can do without
    }
    return waiting_call(linux_futex, a);
}

}  // namespace p18
