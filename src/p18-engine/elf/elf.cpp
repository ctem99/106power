#include "elf.h"

#include <llvm/ADT/StringExtras.h>
#include <llvm/BinaryFormat/ELF.h>

#include "../runtime/program.h"

namespace p18 {

using namespace llvm::ELF;

const elf_segment *elf_program::code_at(u64 address) const {
    for (const elf_segment &s : segments)
        if (s.run && address - s.address < s.bytes.size())
            return &s;
    return nullptr;
}

u64 rights_of(const elf_segment &s) { return (s.write ? u64(guest_write) : 0) | (s.run ? u64(guest_run) : 0); }

// A number of the file, which is little-endian whatever the host is.
static u64 number(const std::string &file, u64 at, u32 bytes) {
    u64 v = 0;
    for (u32 k = 0; k < bytes; k++)
        v |= u64{u8(file[at + k])} << 8 * k;
    return v;
}

static std::string hex(u64 v) { return "0x" + llvm::utohexstr(v, true); }

std::string read_elf(const std::string &file, elf_program *out) {
    if (file.size() < sizeof(Elf64_Ehdr) || file.compare(0, 4, ElfMagic, 4) != 0)
        return "not an ELF file";
    const u64 machine = number(file, offsetof(Elf64_Ehdr, e_machine), 2);
    if (file[EI_CLASS] != ELFCLASS64 || file[EI_DATA] != ELFDATA2LSB || (machine != EM_X86_64 && machine != EM_AARCH64))
        return "neither for x86-64 nor for arm64";
    out->arm64 = machine == EM_AARCH64;
    if (u64 type = number(file, offsetof(Elf64_Ehdr, e_type), 2); type != ET_EXEC)
        return type == ET_DYN ? "a program or library to be moved to an address, not a static program with its own" : "not a program";
    const u64 table = number(file, offsetof(Elf64_Ehdr, e_phoff), 8);
    out->entry = number(file, offsetof(Elf64_Ehdr, e_entry), 8);
    out->header_size = number(file, offsetof(Elf64_Ehdr, e_phentsize), 2);
    out->header_count = number(file, offsetof(Elf64_Ehdr, e_phnum), 2);
    if (out->header_size != sizeof(Elf64_Phdr) || table > file.size() || out->header_count > (file.size() - table) / sizeof(Elf64_Phdr))
        return "its program headers are not in the file";

    for (u64 k = 0; k < out->header_count; k++) {
        const u64 header = table + k * sizeof(Elf64_Phdr);
        auto field = [&](u64 offset, u32 bytes) { return number(file, header + offset, bytes); };
        const u64 type = field(offsetof(Elf64_Phdr, p_type), 4), flags = field(offsetof(Elf64_Phdr, p_flags), 4);
        const u64 offset = field(offsetof(Elf64_Phdr, p_offset), 8), filled = field(offsetof(Elf64_Phdr, p_filesz), 8);
        elf_segment s;
        s.address = field(offsetof(Elf64_Phdr, p_vaddr), 8);
        s.size = field(offsetof(Elf64_Phdr, p_memsz), 8);
        s.from = offset;
        s.write = flags & PF_W;
        s.run = flags & PF_X;
        if (type == PT_INTERP)
            return "it asks for a loader of shared libraries";
        if (type != PT_LOAD || !s.size)
            continue;
        const std::string name = "its segment at " + hex(s.address);
        if (filled > s.size || offset > file.size() || filled > file.size() - offset)
            return name + " is not in the file";
        if (s.address >= guest_program_end || s.size > guest_program_end - s.address)
            return name + " ends above " + hex(guest_program_end) + ", where the engine has its own memory";
        if (!out->segments.empty() && s.address < out->segments.back().address + out->segments.back().size)
            return name + " does not lie behind the one before it";
        if (offset <= table && table < offset + filled)
            out->headers = s.address + (table - offset);     // as Linux finds it, fs/binfmt_elf.c:1209
        s.bytes = file.substr(offset, filled);
        out->segments.push_back(std::move(s));
    }
    if (!out->code_at(out->entry))
        return "its entry " + hex(out->entry) + " is in no segment with code";
    return "";
}

}  // namespace p18
