// The reader of ELF files: static x86-64 and arm64 programs for Linux.
#pragma once
#include <string>
#include <vector>

#include "insn.h"

namespace p18 {

struct elf_segment {
    u64 address, size;
    u64 from;                                         // where its bytes begin in the file
    std::string bytes;                                // what the file has of it; the rest is 0
    bool write, run;
};

struct elf_program {
    bool arm64 = false;                               // else x86-64
    u64 entry = 0;
    u64 headers = 0, header_size = 0, header_count = 0;     // the program headers in memory; `headers` 0 when no segment has them
    std::vector<elf_segment> segments;                // by address, none of size 0, no two overlapping

    const elf_segment *code_at(u64 address) const;    // the segment with instructions there, or null
};

u64 rights_of(const elf_segment &);                   // guest_rights (runtime/program.h)

// Reads the content of a file. Returns what the engine cannot take in it, "" when nothing.
std::string read_elf(const std::string &file, elf_program *out);

}  // namespace p18
