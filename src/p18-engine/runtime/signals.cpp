// What the guest wants done with its signals. Its handlers are kept and told when it asks, but not entered: where a signal
// has a handler, one that would do nothing by itself does nothing, and any other ends the program with a message. Signals
// that are ignored or have their ordinary effect, and those that are blocked, are the host's to deal with. All but SIGSEGV: that
// one is always the runtime's (code.cpp), whatever the guest wants, and never blocked.
#include "runtime.h"

#include "../routines/routine.h"

namespace p18 {

struct action {                                       // asm/signal.h: sigaction as Linux has it
    u64 handler, flags, restorer, mask;
};
enum : u64 { ordinary = 0, ignored = 1 };             // SIG_DFL, SIG_IGN
enum : u64 { restores = 0x4000000 };                  // SA_RESTORER
constexpr u64 smallest_stack = 2048;                  // MINSIGSTKSZ
constexpr u64 signals = 64, kill_signal = 9, stop_signal = 19, fault_signal = 11;
constexpr u64 fault_bit = 1ull << (fault_signal - 1);
constexpr u64 without_effect = 1ull << 17 | 1ull << 18 | 1ull << 23 | 1ull << 28;     // SIGCHLD, SIGCONT, SIGURG, SIGWINCH

static action kept[signals + 1];                      // handler 0: what the host has
static action on_faults;                              // what the guest has set for SIGSEGV; its handler is in `kept` too

extern "C" void p18_signal(int number) {
    (message() << "p18: signal " << u64(number) << " came, for which the program has a handler, which the runtime does not enter").end();
}

static s64 set_action(u64 number, u64 wanted, u64 old, u64 mask_size) {
    number = u32(number);
    if (mask_size != 8 || number - 1 >= signals || (wanted && (number == kill_signal || number == stop_signal)))
        return bad_argument;
    action next{}, now{}, host{};
    if (wanted) {
        const u64 *w = reinterpret_cast<const u64 *>(wanted);
        next = {turned(w[0]), turned(w[1]), turned(w[2]), turned(w[3])};
        host = next;
        host.flags &= ~restores;
        host.restorer = 0;
        if (next.handler > ignored)
            host.handler = without_effect >> number & 1 ? u64(ordinary) : reinterpret_cast<u64>(p18_signal);
    }
    {
        const held all;
        if (number == fault_signal) {
            now = on_faults;
            if (wanted)
                on_faults = next;
        } else if (const s64 r = system_call(linux_rt_sigaction, number, wanted ? reinterpret_cast<u64>(&host) : 0, reinterpret_cast<u64>(&now), 8); r < 0) {
            return r;
        }
        if (kept[number].handler)
            now = kept[number];
        if (wanted)
            kept[number] = next.handler > ignored ? next : action{};
    }
    if (old) {
        u64 *o = reinterpret_cast<u64 *>(old);
        o[0] = turned(now.handler), o[1] = turned(now.flags), o[2] = turned(now.restorer), o[3] = turned(now.mask);
    }
    return 0;
}

static s64 set_mask(u64 how, u64 wanted, u64 old, u64 size) {
    enum : u64 { blocks = 0, unblocks = 1, sets = 2 };
    if (size != 8)
        return bad_argument;
    u64 mask = wanted ? turned(*reinterpret_cast<const u64 *>(wanted)) : 0, before = 0;
    bool &kept_blocked = current().faults_blocked;
    const bool named = mask & fault_bit, blocked = kept_blocked;
    mask &= ~fault_bit;
    const s64 r = system_call(linux_rt_sigprocmask, how, wanted ? reinterpret_cast<u64>(&mask) : 0, reinterpret_cast<u64>(&before), 8);
    if (r < 0)
        return r;
    if (wanted)
        kept_blocked = u32(how) == sets ? named : u32(how) == blocks ? blocked || named : blocked && !named;
    if (old)
        *reinterpret_cast<u64 *>(old) = turned(before | (blocked ? fault_bit : 0));
    return 0;
}

void start_faults(const fault_setting &found) {
    on_faults.handler = found.ignored ? ignored : ordinary;
    current().faults_blocked = found.blocked;
}

// A program that is started finds a signal ignored or blocked as this one has left it. No other thread may fault meanwhile.
s64 with_guest_faults(s64 (*start_program)(u64 (&)[6]), u64 (&argument)[6]) {
    const bool faults_blocked = current().faults_blocked;
    const held all;
    const others_stopped now;
    const action ignore = {ignored, 0, 0, 0};
    const u64 bit = fault_bit;
    action ours{};
    if (on_faults.handler == ignored)
        system_call(linux_rt_sigaction, fault_signal, reinterpret_cast<u64>(&ignore), reinterpret_cast<u64>(&ours), 8);
    if (faults_blocked)
        system_call(linux_rt_sigprocmask, 0, reinterpret_cast<u64>(&bit), 0, 8);
    const s64 r = start_program(argument);
    if (faults_blocked)
        system_call(linux_rt_sigprocmask, 1, reinterpret_cast<u64>(&bit), 0, 8);
    if (on_faults.handler == ignored)
        system_call(linux_rt_sigaction, fault_signal, reinterpret_cast<u64>(&ours), 0, 8);
    return r;
}

bool guest_fault(const system_fault &f) {
    if (kept[fault_signal].handler)
        p18_signal(fault_signal);
    return f.sent && on_faults.handler == ignored;
}

static s64 set_stack(u64 wanted, u64 old) {
    thread &t = current();
    const u64 at = t.stack_at, flags = t.stack_flags, size = t.stack_size;
    if (wanted) {
        const u64 *w = reinterpret_cast<const u64 *>(wanted);
        const u64 how = turned(*reinterpret_cast<const u32 *>(wanted + 8)), bytes = turned(w[2]);      // stack_t (asm/signal.h) has a u32 there
        const bool none = how & stack_disabled;
        if (!none && bytes < smallest_stack)
            return no_memory;
        t.stack_at = none ? 0 : turned(w[0]);
        t.stack_flags = none ? stack_disabled : how;
        t.stack_size = none ? 0 : bytes;
    }
    if (old) {
        u64 *o = reinterpret_cast<u64 *>(old);
        o[0] = turned(at), o[1] = 0, o[2] = turned(size);
        *reinterpret_cast<u32 *>(old + 8) = turned(u32(flags));
    }
    return 0;
}

// A program that waits so for a signal without effect waits for its handler to have run, which would be for ever.
static s64 wait_for_signal(u64 number, u64 (&a)[6]) {
    u64 blocked = 0;
    if (number == linux_pause)
        system_call(linux_rt_sigprocmask, 0, 0, reinterpret_cast<u64>(&blocked), 8);
    else if (a[1] != 8)
        return bad_argument;
    else
        blocked = turned(*reinterpret_cast<const u64 *>(a[0]));
    for (u64 n = 1; n <= signals; n++)
        if (kept[n].handler && without_effect >> n & 1 && !(blocked >> (n - 1) & 1))
            refuse("to wait until a signal's handler has run");
    return waiting_call(linux_rt_sigsuspend, {reinterpret_cast<u64>(&blocked), 8});
}

s64 signal_call(u64 number, u64 (&a)[6]) {
    switch (number) {
    case linux_rt_sigaction: return set_action(a[0], a[1], a[2], a[3]);
    case linux_rt_sigprocmask: return set_mask(a[0], a[1], a[2], a[3]);
    case linux_sigaltstack: return set_stack(a[0], a[1]);
    default: return wait_for_signal(number, a);
    }
}

}  // namespace p18
