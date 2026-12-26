// The JIT's tables, the code all regions share, and how regions become reachable and unreachable while threads run.
#include "maker.h"
#include "whole.h"

namespace p18 {

constexpr s64 at_lookup = __builtin_offsetof(state, lookup), at_gpr = __builtin_offsetof(state, gpr);
constexpr u32 first_saved = 14, saved = 18, enter_frame = 112 + 8 * saved;

// ---- shared code

static void guest_to_state(code &c) {
    for (u32 k = 0; k < 16; k++)
        std(c, host_of(k), at_gpr + 8 * k, state_register);
}

static void guest_from_state(code &c) {
    for (u32 k = 0; k < 16; k++)
        ld(c, host_of(k), at_gpr + 8 * k, state_register);
}

// The function pointer of the region at the address in r3 into r4, from the thread's table or else from p18_find; "equal" when
// it is one of the JIT's. r3 and the link register stay.
static void look_up(jit &j) {
    code &c = j.out;
    u32 miss = 0;
    if (!j.opt.halve) {
        ld(c, 4, at_lookup, state_register);
        rldic(c, 5, 3, 4, 64 - 16 - 4);                  // the address's low 16 bits, times the size of an entry
        add(c, 4, 4, 5);
        ld(c, 5, __builtin_offsetof(lookup_entry, address), 4);
        cmpld(c, 0, 5, 3);
        ld(c, 4, __builtin_offsetof(lookup_entry, code), 4);
        miss = c.at;
        bc(c, is_eq, true, c.at + 9);
    }
    std(c, 3, frame_address, 1);
    mflr(c, 0);
    std(c, 0, frame_free, 1);
    mr(c, 4, 3);
    bl(c, j.at.find);
    ld(c, 0, frame_free, 1);
    mtlr(c, 0);
    mr(c, 4, 3);
    ld(c, 3, frame_address, 1);
    if (miss && !c.full)
        c.base[miss] = condition_word(miss, c.at, is_eq, true);
    // which kind it is: the JIT's regions are in one area, aligned to its size
    constant(c, 12, u64(reinterpret_cast<__UINTPTR_TYPE__>(c.base)));
    subf(c, 5, 12, 4);
    srdi(c, 5, 5, u32(__builtin_ctz(c.room * 4)));
    cmpldi(c, 0, 5, 0);
}

static void make_shared(jit &j) {
    code &c = j.out;
    const s64 to_polled = 4 * words_before(c), to_called = to_polled - 12;
    static_assert(__builtin_offsetof(state, poll_page) == 8 && __builtin_offsetof(lookup_entry, code) == 8 && sizeof(lookup_entry) == 16);

    // from outside: r3 the state, r11 the offset of the region's `called` door in the area
    j.at.enter = c.at;
    mflr(c, 0);
    std(c, 0, 16, 1);
    stdu(c, 1, -s64{enter_frame}, 1);
    for (u32 k = 0; k < saved; k++)
        std(c, first_saved + k, 112 + 8 * k, 1);
    mr(c, state_register, 3);
    ld(c, page_register, __builtin_offsetof(state, poll_page), state_register);
    guest_from_state(c);
    constant(c, 12, u64(reinterpret_cast<__UINTPTR_TYPE__>(c.base)));
    add(c, 12, 12, 11);
    mtctr(c, 12);
    bctrl(c);
    guest_to_state(c);
    for (u32 k = 0; k < saved; k++)
        ld(c, first_saved + k, 112 + 8 * k, 1);
    addi(c, 1, 1, enter_frame);
    ld(c, 0, 16, 1);
    mtlr(c, 0);
    blr(c);

    // out of a region: r3 the address to go on at
    j.at.leave = c.at;
    addi(c, 1, 1, frame_size);
    ld(c, 0, 16, 1);
    mtlr(c, 0);
    blr(c);

    // a routine of the runtime, its code at r12 and its arguments after the state in r4 on
    j.at.call_state = c.at;
    mflr(c, 0);
    std(c, 0, frame_link, 1);
    guest_to_state(c);
    mr(c, 3, state_register);
    mtctr(c, 12);
    bctrl(c);
    guest_from_state(c);
    ld(c, 0, frame_link, 1);
    mtlr(c, 0);
    blr(c);
    struct {
        u32 *at;
        u64 code;
    } const routines[] = {{&j.at.find, j.host.find}, {&j.at.trap, j.host.trap}, {&j.at.untranslated, j.host.untranslated},
                          {&j.at.update, j.host.update}, {&j.at.string, j.host.string}, {&j.at.divide, j.host.divide},
                          {&j.at.whole, j.host.whole}, {&j.at.changed, j.host.changed}};
    for (const auto &r : routines) {
        *r.at = c.at;
        constant(c, 12, r.code);
        b(c, j.at.call_state);
    }
    j.at.drop = c.at;                                    // the address is in r3
    mr(c, 4, 3);
    constant(c, 12, j.host.drop_stack);
    b(c, j.at.call_state);

    // An instruction by the routine that does it whole (whole.h), its words at r4. The region has stored the flags; it goes on
    // behind the bl, or it is left when there is an exception, which comes in r3.
    j.at.instruction = c.at;
    mflr(c, 0);
    std(c, 0, frame_other, 1);
    ld(c, 0, __builtin_offsetof(whole_instruction, pc), 4);
    std(c, 0, __builtin_offsetof(state, rip), state_register);
    bl(c, j.at.whole);
    cmpldi(c, 0, 3, 0);
    const u32 raised = c.at;
    bc(c, is_eq, false, c.at + 4);
    ld(c, 0, frame_other, 1);
    mtlr(c, 0);
    blr(c);
    if (!c.full)
        c.base[raised] = condition_word(raised, c.at, is_eq, false);
    rldicl(c, 4, 3, 0, 32);
    rldicl(c, 5, 3, 32, 32);
    bl(c, j.at.trap);
    b(c, j.at.leave);
    // the same for a rare case of an instruction that the region has code for: the guest goes on in the region after it
    j.at.seldom = c.at;
    std(c, 4, frame_free, 1);
    bl(c, j.at.instruction);
    ld(c, 4, frame_free, 1);
    ld(c, 3, __builtin_offsetof(whole_instruction, next), 4);
    const u32 on = c.at;
    b(c, c.at);                                          // to jump_address, further on

    // a guest call to the address in r3, reached by bl: the region returns to where the bl is
    j.at.call_address = c.at;
    look_up(j);
    u32 other = c.at;
    bc(c, is_eq, false, c.at + 4);
    addi(c, 4, 4, to_called);
    mtctr(c, 4);
    bctr(c);
    if (!c.full)
        c.base[other] = condition_word(other, c.at, is_eq, false);
    mflr(c, 0);                                          // the translator's
    std(c, 0, frame_address, 1);
    guest_to_state(c);
    mr(c, 3, state_register);
    if (c.little) {                                      // ELFv2: r12 is the function, and r2 is not used here
        mr(c, 12, 4);
        mtctr(c, 12);
        bctrl(c);
    } else {                                             // ELFv1: a descriptor, with the function's own r2
        std(c, 2, 40, 1);
        ld(c, 0, 0, 4);
        ld(c, 2, 8, 4);
        mtctr(c, 0);
        bctrl(c);
        ld(c, 2, 40, 1);
    }
    guest_from_state(c);
    ld(c, 0, frame_address, 1);
    mtlr(c, 0);
    blr(c);

    // a guest jump to the address in r3
    j.at.jump_address = c.at;
    if (!c.full)
        c.base[on] = branch_word(on, c.at, false);
    look_up(j);
    bc(c, is_eq, false, j.at.leave);                     // the translator's: from whoever called this one's
    addi(c, 4, 4, to_polled);
    mtctr(c, 4);
    bctr(c);
    // the same from a region at that address whose bytes have changed
    const u32 changed = j.at.changed;
    j.at.changed = c.at;
    mr(c, 4, 3);
    bl(c, changed);
    b(c, j.at.jump_address);

    // A call came back to the address in r3, which is not the one after it. As long as rsp is below where it was before the
    // call, the guest goes on in what it called; else it has left the caller too, or goes on after it by other ways.
    // That may be a loop of the translator's regions, so the poll page is read (jit_empty has its fault_point).
    j.at.elsewhere = c.at;
    mflr(c, 0);
    std(c, 0, frame_other, 1);
    const u32 again = c.at;
    std(c, 3, __builtin_offsetof(state, rip), state_register);
    j.at.poll = c.at;
    lbz(c, 0, 0, page_register);
    ld(c, 4, frame_sp, 1);
    cmpld(c, 0, rsp, 4);
    bc(c, is_lt, false, j.at.leave);
    bl(c, j.at.call_address);
    ld(c, 4, frame_next, 1);
    cmpld(c, 0, 3, 4);
    bc(c, is_eq, false, again);
    ld(c, 0, frame_other, 1);
    mtlr(c, 0);
    blr(c);

    // The six flags of the state block in r3, which are in it as such from now on; and CF alone, in the lowest bit of r3.
    constexpr s64 at_kind = __builtin_offsetof(state, flag_kind), at_bits = __builtin_offsetof(state, flag_bits);
    j.at.flags = c.at;
    ld(c, 3, at_kind, state_register);
    ld(c, 6, at_bits, state_register);
    cmpldi(c, 0, 3, flags_plain);
    const u32 slow = c.at;
    bc(c, is_eq, false, c.at + 3);
    andi_(c, 3, 6, u32(six_flags));
    blr(c);
    mflr(c, 0);
    std(c, 0, frame_link, 1);
    ld(c, 4, __builtin_offsetof(state, flag_result), state_register);
    ld(c, 5, __builtin_offsetof(state, flag_operand), state_register);
    constant(c, 12, j.host.flags);
    mtctr(c, 12);
    bctrl(c);
    li(c, 0, flags_plain);
    std(c, 0, at_kind, state_register);
    std(c, 3, at_bits, state_register);
    ld(c, 0, frame_link, 1);
    mtlr(c, 0);
    blr(c);
    j.at.carry = c.at;
    ld(c, 3, at_kind, state_register);
    clear_above(c, 4, 3, 8);
    cmpldi(c, 0, 4, flags_plain);
    cmpldi(c, 1, 4, flags_result);
    cror(c, is_eq, is_eq, 4 + is_eq);
    ld(c, 6, at_bits, state_register);
    bc(c, is_eq, false, slow + 3);
    mr(c, 3, 6);
    blr(c);
    j.at.end = c.at;
}

// ---- reachable for other processors

// Power ISA 2.07B Book II 1.9: what makes storage written as data right for instruction fetch. Its last step, an isync by each
// thread before it runs the new code, is at the end of jit_find.
static void publish(const code &c, u32 from, u32 to) {
#ifdef __powerpc64__
    constexpr u64 cache_block = 128;                     // bytes, of POWER8
    const u64 first = reinterpret_cast<u64>(c.base + from) & ~(cache_block - 1), end = reinterpret_cast<u64>(c.base + to);
    for (u64 at = first; at < end; at += cache_block)
        asm volatile("dcbst 0,%0" : : "r"(at) : "memory");
    asm volatile("sync" : : : "memory");
    for (u64 at = first; at < end; at += cache_block)
        asm volatile("icbi 0,%0" : : "r"(at) : "memory");
    asm volatile("sync" : : : "memory");
#else
    (void)c, (void)from, (void)to;
#endif
}

static void discard_prefetched() {
#ifdef __powerpc64__
    asm volatile("isync" : : : "memory");
#endif
}

// Where a site's branch goes: to the region when there is one, else to its stub. False: it goes there already.
static bool turn_site(jit &j, const site &s, const block *k) {
    const u32 to = !k ? s.stub : s.to == door::called ? k->code - 3 : s.to == door::inner ? k->code + 1 : k->code;
    const u32 word = branch_word(s.word, to, s.to == door::called);
    if (j.out.base[s.word] == word)
        return false;
    __atomic_store_n(&j.out.base[s.word], word, __ATOMIC_RELAXED);
    return true;
}

// ---- the tables

static u32 hash_of(const jit &j, u64 address) { return u32((address ^ address >> 15) * 0x9E3779B1 >> 12) & (j.hashes - 1); }

constexpr u64 guest_page = 4096;                         // what the blocks are listed by; a region goes on into the next one at most
static_assert(most_region_bytes <= guest_page);
static u32 &blocks_from(const jit &j, u64 page) { return j.pages[(page ^ page >> 13) & (j.hashes / 2 - 1)]; }

// The block of an address; made when there is none, 0 when there is no room for it.
static block *block_at(jit &j, u64 address, bool plain) {
    u32 &head = j.heads[hash_of(j, address)];
    for (u32 n = head; n; n = j.blocks[n].next)
        if (j.blocks[n].address == address && j.blocks[n].plain == plain)
            return &j.blocks[n];
    if (j.nblocks == j.most_blocks)
        return nullptr;
    block &k = j.blocks[j.nblocks];
    u32 &beside = blocks_from(j, address / guest_page);
    k = {address, 0, 0, 0, head, beside, 0, 0, 0, true, plain, watched::no};
    head = beside = j.nblocks++;
    return &k;
}

// The jumps of the region just made become sites, and go to the regions that are there.
static bool add_sites(jit &j) {
    const maker &m = *j.make;
    if (j.opt.halve)
        return true;                                     // through their stubs for good
    for (u32 n = 0; n < m.njumps; n++) {
        block *to = block_at(j, m.jumps[n].target, false);
        if (!to || j.nsites == j.most_sites)
            return false;
        site &s = j.sites[j.nsites];
        s = {m.jumps[n].word, m.jumps[n].stub, to->jumps, m.jumps[n].to};
        to->jumps = j.nsites++;
        if (to->code)
            turn_site(j, s, to);
    }
    return true;
}

struct in_turn {
    u32 &lock;
    in_turn(u32 &l) : lock(l) {
        while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE))
            while (__atomic_load_n(&lock, __ATOMIC_RELAXED)) {
            }
    }
    ~in_turn() { __atomic_store_n(&lock, 0, __ATOMIC_RELEASE); }
};

static watched watch_of(const jit &j, u64 address) { return j.guest.watch ? j.guest.watch(j.guest.context, address) : watched::no; }

// Whether the guest still has the bytes that a region was made of. They are guarded first, so that they stay what they are.
static bool unchanged(const jit &j, const block &k) {
    if (k.watch == watched::no && !j.guest.guard(j.guest.context, k.address, k.address + k.length))
        return false;
    const u8 *const made_of = reinterpret_cast<const u8 *>(j.out.base + k.bytes);
    for (u32 done = 0; done < k.length;) {
        u32 available = 0;
        const u8 *now = j.guest.bytes(j.guest.context, k.address + done, &available);
        if (!now)
            return false;
        for (; available && done < k.length; available--, done++)
            if (*now++ != made_of[done])
                return false;
    }
    return true;
}

static void wait_for_link(jit &j, block &k) {
    if (k.waits)
        return;
    const u32 n = u32(&k - j.blocks);
    k.waits = j.waiting ? j.waiting : n;
    j.waiting = n;
}

region jit_find(jit *j, u64 address, bool usual) {
    const in_turn alone(j->lock);
    j->usual = usual;
    const bool plain = ++j->crossings > j->opt.whole && j->opt.halve;
    code &c = j->out;
    block *k = block_at(*j, address, plain);
    if (!k)
        return nullptr;
    if (!k->code) {
        const u32 from = c.at;
        if (k->asleep && k->watch == watch_of(*j, address) && unchanged(*j, *k)) {
            k->code = k->asleep;
            j->count.woken++;
        } else {
            do {
                if (c.full)
                    return nullptr;
                k->watch = watch_of(*j, address);
                j->make->run(*k);
                if (c.full || !add_sites(*j)) {
                    c.full = true;
                    k->code = 0;
                    return nullptr;
                }
                j->count.made++;
            } while (k->bytes && !unchanged(*j, *k));    // another thread wrote there meanwhile, or there is no guard
            publish(c, from, c.at);
        }
        k->turn = j->turn;
        for (u32 n = k->jumps; n; n = j->sites[n].next) {
            if (j->sites[n].word >= from)
                continue;
            if (j->several) {
                wait_for_link(*j, *k);
                break;
            }
            turn_site(*j, j->sites[n], k);
            publish(c, j->sites[n].word, j->sites[n].word + 1);
        }
    }
    __atomic_store_n(&j->known_faults, j->nfaults, __ATOMIC_RELEASE);
    discard_prefetched();
    return region_of(*j, k->code);
}

region jit_once(jit *j, u64 address, bool usual) {
    const in_turn alone(j->lock);
    j->usual = usual;
    code &c = j->out;
    const u32 from = c.at;
    j->single = {address, j->single.entries, 0, 0, 0, 0, 0, 0, 0, true, true, watched::no};
    if (!c.full)
        j->make->run(j->single);
    if (c.full || !add_sites(*j)) {
        c.full = true;
        return nullptr;
    }
    j->count.made++;
    publish(c, from, c.at);
    __atomic_store_n(&j->known_faults, j->nfaults, __ATOMIC_RELEASE);
    discard_prefetched();
    return region_of(*j, j->single.code);
}

void jit_turn(jit *j) {
    const in_turn alone(j->lock);
    j->turn++;
}

void jit_link(jit *j) {
    const in_turn alone(j->lock);
    u32 n = j->waiting;
    j->waiting = 0;
    for (bool more = n != 0; more;) {
        block &k = j->blocks[n];
        more = k.waits != n;
        n = k.waits;
        k.waits = 0;
        if (k.code && k.turn == j->turn) {
            wait_for_link(*j, k);
            continue;
        }
        for (u32 s = k.code ? k.jumps : 0; s; s = j->sites[s].next)
            if (turn_site(*j, j->sites[s], &k)) {
                publish(j->out, j->sites[s].word, j->sites[s].word + 1);
                j->count.linked++;
            }
    }
}

static void drop(jit &j, block &k) {
    if (!k.code)
        return;
    k.asleep = k.bytes && k.whole ? k.code : 0;
    k.code = 0;
    j.count.dropped++;
    for (u32 s = k.jumps; s; s = j.sites[s].next) {
        if (turn_site(j, j.sites[s], nullptr))
            publish(j.out, j.sites[s].word, j.sites[s].word + 1);
    }
    if (j.guest.dropped)
        j.guest.dropped(j.guest.context, k.address);
}

void jit_drop(jit *j, u64 from, u64 to) {
    const in_turn alone(j->lock);
    auto drop_if_there = [&](block &k) {
        if (k.address < to && k.address + k.length > from)
            drop(*j, k);
    };
    const u64 first = from / guest_page - (from >= guest_page), pages = (to - 1) / guest_page - first + 1;
    if (from >= to)
        return;
    if (pages >= j->nblocks) {
        for (u32 n = 1; n < j->nblocks; n++)
            drop_if_there(j->blocks[n]);
        return;
    }
    for (u64 page = first; page < first + pages; page++)
        for (u32 n = blocks_from(*j, page); n; n = j->blocks[n].beside)
            drop_if_there(j->blocks[n]);
}

void jit_forget(jit *j, u64 address) {
    const in_turn alone(j->lock);
    for (u32 n = j->heads[hash_of(*j, address)]; n; n = j->blocks[n].next)
        if (j->blocks[n].address == address) {
            drop(*j, j->blocks[n]);
            j->blocks[n].asleep = 0;
        }
}

u64 jit_entered(const jit *j) {
    u64 sum = j->count.entered + j->single.entries;
    for (u32 n = 1; n < j->nblocks; n++)
        sum += j->blocks[n].entries;
    return sum;
}

void jit_empty(jit *j) {
    const in_turn alone(j->lock);
    j->count.entered = jit_entered(j);
    j->count.emptied++;
    j->single.entries = 0;
    for (u32 n = 0; n < j->hashes; n++)
        j->heads[n] = 0;
    for (u32 n = 0; n < j->hashes / 2; n++)
        j->pages[n] = 0;
    j->nblocks = j->nsites = 1;                          // number 0 is none
    j->nfaults = j->nrecords = j->known_faults = 1;
    j->faults[0] = {j->at.poll, 0, 0};                   // the address is in state::rip, the flags are in the block
    j->records[0] = {};
    j->waiting = 0;
    j->out.at = j->at.end;
    j->out.full = false;
    j->out.literals = j->out.room;
}

bool jit_has(const jit *j, u64 pc) {
    const u64 base = u64(reinterpret_cast<__UINTPTR_TYPE__>(j->out.base));
    return pc - base < u64{j->out.at} * 4;
}

struct here {
    void *at;
};
}  // namespace p18

inline void *operator new(__SIZE_TYPE__, p18::here h) noexcept { return h.at; }

namespace p18 {

bool jit_start(jit *j, const jit_options &opt, const jit_host &host, const jit_memory &m, const jit_guest &guest) {
    const u64 area = u64(reinterpret_cast<__UINTPTR_TYPE__>(m.area)), tables = u64(reinterpret_cast<__UINTPTR_TYPE__>(m.tables));
    constexpr u64 least = 0x10000;
    if (m.area_bytes < least || m.area_bytes > 32u << 20 || (m.area_bytes & (m.area_bytes - 1)) || (area & (m.area_bytes - 1)) || (tables & 15) ||
        m.table_bytes < sizeof(maker) + least)
        return false;
    *j = {};
    j->opt = opt;
    j->host = host;
    j->out = {static_cast<u32 *>(m.area), 0, u32(m.area_bytes / 4), opt.little, false, u32(m.area_bytes / 4)};
    j->guest = guest;
    j->nblocks = 1;
    j->lacks = families;
    char *at = static_cast<char *>(m.tables);
    j->make = new (here{at}) maker(*j);
    at += (sizeof(maker) + 15) & ~u64{15};
    const u64 room = m.table_bytes - ((sizeof(maker) + 15) & ~u64{15});
    // What a region of some 6 guest instructions needs: a block and two of the targets, 2 sites, and for each access a place
    // that may fault, with a record for most.
    auto part = [&]<class entry>(entry *&table, u64 of_100) {
        const u64 n = room * of_100 / 100 / sizeof(entry);
        table = reinterpret_cast<entry *>(at);
        at += (n * sizeof(entry)) & ~u64{15};
        return u32(((n * sizeof(entry)) & ~u64{15}) / sizeof(entry));
    };
    j->most_blocks = part(j->blocks, 26);
    j->most_sites = part(j->sites, 17);
    j->most_faults = part(j->faults, 24);
    j->most_records = part(j->records, 27);
    const u32 most = part(j->heads, 4);
    for (j->hashes = 2; j->hashes * 2 <= most;)
        j->hashes *= 2;
    if (part(j->pages, 2) < j->hashes / 2)
        return false;
    make_shared(*j);
    publish(j->out, 0, j->at.end);
    jit_empty(j);
    j->count = {};
    return !j->out.full;
}

}  // namespace p18
