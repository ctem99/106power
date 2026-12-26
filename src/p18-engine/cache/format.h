// The kept file: the translated code of one program, so that the next start translates nothing. cache/write.cpp makes it for
// the translator, cache/open.cpp checks and maps it for the runtime. An offset counts from the file's beginning. Numbers of
// more than a byte are in the byte order of the host the code is for.
//
//   0       kept_head         what the file is for. Each field is compared with what the start wants, and named when it differs
//   256     kept_contents     where the rest is
//   65536   the code          with its constants; position-independent but for the tables. Mapped to be read and run
//           the tables        what holds addresses: function descriptors, the table of contents, the linkage to the runtime.
//                             From a multiple of 65536 on. Filled at the start, only read from then on
//           the lists         entries, segments, faults, their values, pages, moves, imports, pages with code and
//                             their regions, each from a multiple of 8 on
#pragma once
#include "../state.h"

namespace p18 {

constexpr char kept_magic[8] = {'P', '1', '8', 'k', 'e', 'p', 't', '\n'};
enum kept_order : u8 { kept_big = 1, kept_little = 2 };
constexpr u8 kept_format = 2;                         // changes with any change of what this file states

// What the code was made for. Another one in the file is a reason to make the file again.
struct kept_options {
    u64 processor;                                    // the host's level: 8, POWER8
    u64 order;                                        // order.h
    u64 denormals;                                    // 0: MXCSR's DE is not raised for each denormal operand
    u64 guest_level;                                  // the x86-64 level cpuid shows: 2, x86-64-v2
};
constexpr u64 kept_processor = 8, kept_denormals = 0, kept_guest_level = 2;

struct kept_head {
    char magic[8];
    u8 byte_order;                                    // kept_order; a byte, as is the format, so that either host can read it
    u8 format;
    u8 room_1[6];                                     // all room is 0
    u8 engine[32];                                    // the engine's version: sha256 of its sources and of LLVM's version
    kept_options options;
    u8 input[32];                                     // sha256 of the program's file
    u64 input_size;
    u64 length;                                       // of this file
    u64 owner;                                        // the user who made it, by number
    u8 room_2[88];
    // sha256 of the sha256s of the pieces of all that follows, 65536 bytes each but the last
    u8 sum[32];
};
constexpr u64 kept_piece = 65536, kept_page = 65536;  // kept_page: no host has larger pages
static_assert(sizeof(kept_head) == 256);

struct kept_list { u64 at, count; };

struct kept_contents {
    u64 entry, headers, header_size, header_count;    // as in guest_program (runtime/program.h)
    kept_list code, tables;                           // count: bytes
    kept_list entries, segments, faults, values, pages, moves, imports;      // values: bytes
    kept_list code_pages, page_regions;               // guest_code_page and u32, as in guest_program
    u64 room[4];
};

// By guest address: where a region is. `code` is what a function pointer to it points to.
struct kept_entry {
    u64 guest, code;
    u64 count;                                        // how often it was entered; 0: nobody counted
};

// Segments of the program. Their bytes are not kept: they are in the program's file, from `from` on.
struct kept_segment { u64 address, size, filled, from, rights; };

// The fault map, by the offset of the host's instruction. `values`: what of the guest is where, at that offset of the list:
// u8 kind, u8 n, n pairs of u8 (lift/memory.cpp).
struct kept_fault {
    u32 code, values;
    u64 guest;                                        // the guest's instruction; 0: state.rip has it
};

// The sha256 of each page of 4096 bytes with code, as the program has it in memory at its start.
struct kept_page_sum {
    u64 address;
    u8 sum[32];
};

using kept_move = u32;                                // where an offset stands that has to become an address

// Where something of the runtime's is to stand.
struct kept_import {
    u32 at;
    u16 symbol;                                       // runtime_symbol
    u16 whole;                                        // 1: the function's descriptor of 24 bytes (ELFv1), 0: the address
};

// What the code asks of the runtime, by number: state.h, routines/locked.cpp, and what a compiler takes for granted.
#define P18_RUNTIME_SYMBOLS(X) \
    X(p18_find) X(p18_drop_stack) X(p18_syscall) X(p18_load_segment) X(p18_host_threads) X(p18_trap) X(p18_untranslated) \
    X(p18_across) X(memcpy) X(memset)
enum runtime_symbol : u16 {
#define P18_NUMBER(name) symbol_##name,
    P18_RUNTIME_SYMBOLS(P18_NUMBER)
#undef P18_NUMBER
    runtime_symbols,
};

}  // namespace p18
