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

enum guest_rights : u64 { guest_write = 1 };          // all of it can be read

struct guest_segment {
    u64 address, size;
    u64 filled;                                       // so many bytes come from the file, the others are 0
    const u8 *bytes;
    u64 rights;
};

struct guest_program {
    u64 entry;
    u64 headers, header_size, header_count;           // the program headers in guest memory; 0 when no segment has them
    u64 order;                                        // order.h: how the regions keep x86's order
    u64 segments;
    const guest_segment *segment;                     // by address
    u64 regions;
    const lookup_entry *region;                       // by address
};

// Of a program with its regions linked in. The runtime linked alone has none and takes both from a kept file (cache/open.cpp).
extern "C" [[gnu::weak]] const guest_program p18_program;

}  // namespace p18
