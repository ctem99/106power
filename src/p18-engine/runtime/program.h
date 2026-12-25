// What the translator (elf/translate.cpp) hands to the runtime: the guest's program and the regions made of it. Every member
// has 8 bytes, in the host's byte order.
#pragma once
#include "state.h"

namespace p18 {

// Where things lie. Guest addresses are host addresses. The runtime and the regions are linked at engine_base; the guest's
// stack ends at guest_end, and its program has to end below the stack. Linux with pages of 4 KB gives a program 64 TB, up to
// 0x400000000000 (Linux arch/powerpc/include/asm/task_size_64.h:9).
constexpr u64 engine_base = 0x300000000000, guest_end = 0x2FFFFFFF0000, guest_program_end = 0x2FFF00000000;
constexpr u64 kept_base = 0x310000000000;             // a kept file (cache/format.h) is mapped here

enum guest_rights : u64 { guest_write = 1, guest_run = 2 };                    // all of it can be read

struct guest_segment {
    u64 address, size;
    u64 filled;                                       // so many bytes come from the file, the others are 0
    const u8 *bytes;
    u64 rights;
};

// A page of 4096 bytes with code, and the regions that were made of it: `count` numbers from page_region[first] on.
struct guest_code_page {
    u64 address, first, count;
};

struct guest_program {
    u64 entry;
    u64 headers, header_size, header_count;           // the program headers in guest memory; 0 when no segment has them
    u64 order;                                        // order.h: how the regions keep x86's order
    u64 segments;
    const guest_segment *segment;                     // by address
    u64 regions;
    const lookup_entry *region;                       // by address
    u64 pages;
    const guest_code_page *page;                      // by address
    const u32 *page_region;
};

// What lies right before the first instruction of each region: code that returns the region's own guest address. A region
// whose guest code has changed gets a branch to it as its first instruction, one word; who calls the region by its name then
// looks the address up. Returns the number of words, which keeps the region at a multiple of 16 bytes.
constexpr u32 most_gone_words = 8;
constexpr u32 gone_code(u64 address, u32 (&word)[most_gone_words]) {
    constexpr u32 nop = 0x60000000, blr = 0x4E800020;
    const u32 high = u32(address >> 32), middle = u32(address >> 16) & 0xFFFF, low = u32(address) & 0xFFFF;
    if (address >> 31 == 0) {
        word[0] = nop;
        word[1] = 0x3C600000 | middle;                // lis 3
        word[2] = 0x60630000 | low;                   // ori 3,3
        word[3] = blr;
        return 4;
    }
    word[0] = word[1] = word[2] = nop;
    word[3] = 0x38600000 | high;                      // li 3: high is less than 8000H, since guest_program_end is
    word[4] = 0x786307C6;                             // sldi 3,3,32
    word[5] = 0x64630000 | middle;                    // oris 3,3
    word[6] = 0x60630000 | low;
    word[7] = blr;
    return 8;
}
static_assert(guest_program_end >> 47 == 0);

// Of a program with its regions linked in. The runtime linked alone has none and takes both from a kept file (cache/open.cpp).
extern "C" [[gnu::weak]] const guest_program p18_program;

}  // namespace p18
