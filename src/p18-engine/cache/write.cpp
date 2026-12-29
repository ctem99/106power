#include "cache/write.h"

#include <llvm/ADT/StringExtras.h>
#include <llvm/BinaryFormat/ELF.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/SHA256.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <map>

#include <sys/stat.h>
#include <unistd.h>

#include "cache/folder.h"
#include "cache/format.h"
#include "cache/parts.h"
#include "p18-version.h"
#include "runtime/program.h"

namespace p18 {

using namespace llvm::ELF;
using std::to_string;

namespace {

// The linker puts code and tables where they are in the kept file, so an address it gives is an offset there. What comes
// behind the tables is only read here.
const char script[] = R"(SECTIONS {
  . = 0x10000;
  .text : { *(.text .text.* .stub .glink) *(.rodata .rodata.*) }
  . = ALIGN(0x10000);
  .data.rel.ro : { *(.data.rel.ro .data.rel.ro.*) }
  .data : { *(.data .data.*) *(.bss .bss.* COMMON) }
  .opd : { KEEP(*(.opd)) }
  .branch_lt : { *(.branch_lt) }
  .plt : { *(.plt) }
  .got : ALIGN(256) { *(.got .toc) }
  . = ALIGN(0x10000);
  p18map : { KEEP(*(p18map)) }
  p18entries : { KEEP(*(p18entries)) }
  p18pages : { KEEP(*(p18pages)) }
  p18numbers : { KEEP(*(p18numbers)) }
  .rela.dyn : { *(.rela.*) }
  .rela.plt : { *(.rela.plt) }
  .dynsym : { *(.dynsym) }
  .dynstr : { *(.dynstr) }
  .hash : { *(.hash) }
  .dynamic : { *(.dynamic) }
  /DISCARD/ : { *(.comment) *(.note .note.*) *(.eh_frame) }
}
)";
static_assert(kept_page == 0x10000);

using sha256 = std::array<uint8_t, 32>;

sha256 sum_of(llvm::StringRef bytes) { return llvm::SHA256::hash(llvm::arrayRefFromStringRef(bytes)); }

// Numbers in the host's byte order.
struct ordered {
    bool little;

    u64 get(const std::string &from, u64 at, u32 bytes) const {
        u64 v = 0;
        for (u32 k = 0; k < bytes; k++)
            v = v << 8 | u8(from[at + (little ? bytes - 1 - k : k)]);
        return v;
    }
    void put(std::string &to, u64 at, u64 v, u32 bytes) const {
        for (u32 k = 0; k < bytes; k++, v >>= 8)
            to[at + (little ? k : bytes - 1 - k)] = char(v);
    }
    void add(std::string &to, u64 v, u32 bytes) const {
        to.resize(to.size() + bytes);
        put(to, to.size() - bytes, v, bytes);
    }
};

struct section { u64 type, flags, address, offset, size; };

// What the linker made.
struct linked {
    std::string file;
    ordered number;
    std::map<std::string, section> sections;

    // "" or what is wrong with it
    std::string read() {
        if (file.size() < sizeof(Elf64_Ehdr) || file.compare(0, 4, ElfMagic, 4) != 0)
            return "the linker made no ELF file";
        const u64 table = number.get(file, offsetof(Elf64_Ehdr, e_shoff), 8), count = number.get(file, offsetof(Elf64_Ehdr, e_shnum), 2);
        const u64 names = number.get(file, offsetof(Elf64_Ehdr, e_shstrndx), 2);
        if (table > file.size() || count > (file.size() - table) / sizeof(Elf64_Shdr) || names >= count)
            return "the linker's file has no section headers";
        auto field = [&](u64 k, u64 offset, u32 bytes) { return number.get(file, table + k * sizeof(Elf64_Shdr) + offset, bytes); };
        const u64 text = field(names, offsetof(Elf64_Shdr, sh_offset), 8);
        for (u64 k = 1; k < count; k++) {
            const section s = {field(k, offsetof(Elf64_Shdr, sh_type), 4), field(k, offsetof(Elf64_Shdr, sh_flags), 8),
                               field(k, offsetof(Elf64_Shdr, sh_addr), 8), field(k, offsetof(Elf64_Shdr, sh_offset), 8),
                               field(k, offsetof(Elf64_Shdr, sh_size), 8)};
            if (s.type != SHT_NOBITS && (s.offset > file.size() || s.size > file.size() - s.offset))
                return "a section is not in the linker's file";
            sections[file.c_str() + text + field(k, offsetof(Elf64_Shdr, sh_name), 4)] = s;
        }
        return "";
    }
    section at(const std::string &name) const {
        const auto found = sections.find(name);
        return found == sections.end() ? section{} : found->second;
    }
};

// The kept file from the linker's one. Returns what is wrong, or "".
std::string convert(const linked &from, const options &opt, const elf_program &program, const std::string &input, std::string *out) {
    const ordered &n = from.number;
    std::string &file = *out;
    const section text = from.at(".text"), map = from.at("p18map"), entries = from.at(entries_section);
    if (!text.size || text.address != kept_page || !entries.size)
        return "the linker's file has no regions";
    u64 tables = llvm::alignTo(text.address + text.size, kept_page), tables_end = tables;
    for (const auto &[name, s] : from.sections) {
        if (!(s.flags & SHF_ALLOC) || !s.size || s.address < tables || s.address >= entries.address || name == "p18map")
            continue;
        if (name == ".data")
            return "the translated code has data of its own that it may write to";
        tables_end = std::max(tables_end, s.address + s.size);
    }
    if (map.size && tables_end > map.address)
        return "the linker's file is not laid out as asked";
    file.assign(tables_end, 0);
    for (const auto &[name, s] : from.sections)
        if (s.flags & SHF_ALLOC && s.type != SHT_NOBITS && s.address < tables_end)
            file.replace(s.address, s.size, from.file, s.offset, s.size);

    kept_contents c{};
    c.entry = program.entry, c.headers = program.headers, c.header_size = program.header_size, c.header_count = program.header_count;
    c.code = {text.address, text.size};
    c.tables = {tables, tables_end - tables};

    // what the dynamic linker would do
    std::map<u64, u64> regions;                       // by the place in p18entries
    std::string moves, imports;
    static const char *const symbols[] = {
#define P18_NAME(name) #name,
        P18_RUNTIME_SYMBOLS(P18_NAME)
#undef P18_NAME
    };
    const section dynamic = from.at(".dynsym"), strings = from.at(".dynstr");
    for (const char *relocations : {".rela.dyn", ".rela.plt"}) {
        const section r = from.at(relocations);
        for (u64 at = r.offset; at < r.offset + r.size; at += sizeof(Elf64_Rela)) {
            const u64 place = n.get(from.file, at, 8), info = n.get(from.file, at + 8, 8), type = info & 0xFFFFFFFF;
            u64 value = n.get(from.file, at + 16, 8);
            const std::string where = "the relocation at " + llvm::utohexstr(place);
            if (type == R_PPC64_NONE)
                continue;
            const u64 symbol = dynamic.offset + (info >> 32) * sizeof(Elf64_Sym);
            const bool named = type == R_PPC64_ADDR64 || type == R_PPC64_GLOB_DAT || type == R_PPC64_JMP_SLOT;
            if (!named && type != R_PPC64_RELATIVE)
                return where + " is of type " + to_string(type);
            const bool inside = place >= tables && place + 8 <= tables_end;
            if (named && !n.get(from.file, symbol + offsetof(Elf64_Sym, st_shndx), 2)) {
                const std::string name = from.file.c_str() + strings.offset + n.get(from.file, symbol, 4);
                const auto known = std::find(std::begin(symbols), std::end(symbols), name);
                if (known == std::end(symbols) || value || !inside)
                    return where + " is for " + name + ", which the runtime does not give";
                n.add(imports, place, 4);
                n.add(imports, u64(known - std::begin(symbols)), 2);
                n.add(imports, type == R_PPC64_JMP_SLOT && !opt.little, 2);
                c.imports.count++;
                continue;
            }
            if (named)
                value += n.get(from.file, symbol + offsetof(Elf64_Sym, st_value), 8);
            if (place >= entries.address && place < entries.address + entries.size) {
                regions[place] = value;
            } else if (inside) {
                n.put(file, place, value, 8);
                n.add(moves, place, 4);
                c.moves.count++;
            } else {
                return where + " is outside of the tables";
            }
        }
    }

    auto put_list = [&](kept_list &list, const std::string &bytes, u64 count) {
        file.resize(llvm::alignTo(file.size(), 8));
        list = {file.size(), count};
        file += bytes;
    };
    std::map<u64, u64> by_guest;
    for (const auto &[place, code] : regions)
        by_guest[n.get(from.file, entries.offset + (place - 8 - entries.address), 8)] = code;
    if (by_guest.size() != entries.size / 16)
        return "of " + to_string(entries.size / 16) + " regions " + to_string(by_guest.size()) + " have an address of their own";
    std::string list;
    for (const auto &[guest, code] : by_guest)
        for (u64 v : {guest, code, u64{0}})
            n.add(list, v, 8);
    put_list(c.entries, list, by_guest.size());

    list.clear();
    for (const elf_segment &s : program.segments)
        for (u64 v : {s.address, s.size, u64(s.bytes.size()), s.from, rights_of(s)})
            n.add(list, v, 8);
    put_list(c.segments, list, program.segments.size());

    // the fault map as lift/memory.cpp has it; many instructions have their values in the same places
    struct fault { u64 code, values, guest; };
    std::vector<fault> faults;
    std::map<std::string, u64> known;
    std::string values;
    for (u64 at = 0; at < map.size;) {
        const u64 entry = map.offset + at, size = 14 + 2 * u8(from.file[entry + 13]);
        const std::string where = from.file.substr(entry + 12, size - 12);
        const auto [found, added] = known.try_emplace(where, values.size());
        if (added)
            values += where;
        const u64 code = map.address + at + u64(s64(int32_t(n.get(from.file, entry, 4))));
        if (code < text.address || code >= text.address + text.size)
            return "an entry of the fault map is for " + llvm::utohexstr(code) + ", where no code is";
        faults.push_back({code, found->second, n.get(from.file, entry + 4, 8)});
        at = llvm::alignTo(at + size, 4);
    }
    std::sort(faults.begin(), faults.end(), [](const fault &a, const fault &b) { return a.code < b.code; });
    list.clear();
    for (const fault &f : faults)
        n.add(list, f.code, 4), n.add(list, f.values, 4), n.add(list, f.guest, 8);
    put_list(c.faults, list, faults.size());
    put_list(c.values, values, values.size());

    std::map<u64, std::string> pages;                 // of the segments with code, as memory has them
    for (const elf_segment &s : program.segments)
        for (u64 at = s.address & -4096ull; s.run && at < s.address + s.size; at += 4096)
            pages[at] = std::string(4096, 0);
    for (auto &[address, page] : pages)
        for (const elf_segment &s : program.segments) {
            const u64 begin = std::max(address, s.address), end = std::min(address + 4096, s.address + s.bytes.size());
            if (begin < end)
                page.replace(begin - address, end - begin, s.bytes, begin - s.address, end - begin);
        }
    list.clear();
    for (const auto &[address, page] : pages) {
        n.add(list, address, 8);
        list.append(reinterpret_cast<const char *>(sum_of(page).data()), sizeof(sha256));
    }
    put_list(c.pages, list, pages.size());
    const section on_page = from.at(pages_section), numbers_there = from.at(page_regions_section);
    put_list(c.code_pages, from.file.substr(on_page.offset, on_page.size), on_page.size / sizeof(guest_code_page));
    put_list(c.page_regions, from.file.substr(numbers_there.offset, numbers_there.size), numbers_there.size / sizeof(u32));
    put_list(c.moves, moves, c.moves.count);
    put_list(c.imports, imports, c.imports.count);
    if (file.size() >> 32)
        return "the kept file would have more than 4 GB";

    // every member of kept_contents has 8 bytes
    u64 numbers[sizeof c / 8];
    std::memcpy(numbers, &c, sizeof c);
    for (u64 k = 0; k < sizeof c / 8; k++)
        n.put(file, sizeof(kept_head) + 8 * k, numbers[k], 8);

    std::string sums;
    for (u64 at = sizeof(kept_head); at < file.size(); at += kept_piece)
        sums.append(reinterpret_cast<const char *>(sum_of(llvm::StringRef(file).substr(at, kept_piece)).data()), sizeof(sha256));
    auto bytes = [&](u64 at, const void *what, u64 size) { std::memcpy(&file[at], what, size); };
    bytes(offsetof(kept_head, magic), kept_magic, sizeof kept_magic);
    file[offsetof(kept_head, byte_order)] = opt.little ? kept_little : kept_big;
    file[offsetof(kept_head, format)] = kept_format;
    bytes(offsetof(kept_head, engine), engine_version, sizeof engine_version);
    const u64 made_for[] = {kept_processor, u64(opt.order), kept_denormals, kept_guest_level};
    for (u64 k = 0; k < 4; k++)
        n.put(file, offsetof(kept_head, options) + 8 * k, made_for[k], 8);
    bytes(offsetof(kept_head, input), sum_of(input).data(), sizeof(sha256));
    n.put(file, offsetof(kept_head, input_size), input.size(), 8);
    n.put(file, offsetof(kept_head, length), file.size(), 8);
    n.put(file, offsetof(kept_head, owner), geteuid(), 8);
    bytes(offsetof(kept_head, sum), sum_of(sums).data(), sizeof(sha256));
    return "";
}

std::string write_file(const std::string &path, llvm::StringRef bytes) {
    std::error_code error;
    llvm::raw_fd_ostream out(path, error, llvm::sys::fs::OF_None);
    if (!error) {
        out << bytes;
        out.close();
        error = out.error();
        out.clear_error();
    }
    return error ? path + ": " + error.message() : "";
}

std::string in_folder(const options &opt, const std::string &path, const std::string &kept, const std::string &translator,
                      unsigned at_once, const std::string &folder) {
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> read = llvm::MemoryBuffer::getFile(path, false, false, true);
    if (!read)
        return path + " cannot be read: " + read.getError().message();
    const std::string input = (*read)->getBuffer().str();
    elf_program program;
    if (const std::string wrong = read_elf(input, &program); !wrong.empty())
        return path + ": " + wrong;
    if (program.arm64)
        return path + ": is for arm64, of which no file is kept yet";

    // every part reads this copy, so all are of one input whatever happens to the program's file meanwhile
    const std::string copy = folder + "/input", layout = folder + "/script", joined = folder + "/linked";
    for (const auto &[name, bytes] : {std::pair<std::string, llvm::StringRef>{copy, input}, {layout, script}})
        if (const std::string wrong = write_file(name, bytes); !wrong.empty())
            return wrong;
    const std::string order = opt.order == order::sao ? "sao" : opt.order == order::barrier_strict ? "barrier-strict" : "barrier";
    part_work work{translator, {"--order", order}, copy, folder, 0, at_once};
    if (opt.little)
        work.options.push_back("--little");
    for (const elf_segment &s : program.segments)
        if (s.run)
            work.code += s.bytes.size();
    std::vector<std::string> objects;
    if (const std::string why = make_parts(work, &objects); !why.empty())
        return path + " is not translated: " + why;

    // -Bsymbolic: regions call each other directly; what stays open is the runtime's
    std::vector<llvm::StringRef> words = {P18_LINKER, "-m", opt.little ? "elf64lppc" : "elf64ppc", "-shared", "-Bsymbolic", "-z", "now",
                                          "-z", "noexecstack", "--hash-style=sysv", "-T", layout, "-o", joined};
    words.insert(words.end(), objects.begin(), objects.end());
    std::string wrong;
    if (llvm::sys::ExecuteAndWait(P18_LINKER, words, std::nullopt, {}, 0, 0, &wrong))
        return path + ": the parts are not linked by " P18_LINKER + (wrong.empty() ? "" : ": " + wrong);
    read = llvm::MemoryBuffer::getFile(joined, false, false);
    if (!read)
        return joined + ": " + read.getError().message();
    linked from{(*read)->getBuffer().str(), {opt.little}, {}};
    std::string file;
    if (wrong = from.read(); wrong.empty())
        wrong = convert(from, opt, program, input, &file);
    if (!wrong.empty())
        return path + ": " + wrong;

    // who may not read the program is not to read its translation either
    const llvm::ErrorOr<llvm::sys::fs::perms> readers = llvm::sys::fs::getPermissions(path);
    const bool all = readers && *readers & llvm::sys::fs::others_read;
    const std::string whole = folder + "/kept";
    if (wrong = write_file(whole, file); !wrong.empty())
        return wrong;
    if (chmod(whole.c_str(), all ? 0644 : 0600) || rename(whole.c_str(), kept.c_str()))
        return kept + " cannot be put in its place: " + std::strerror(errno);
    return "";
}

}  // namespace

std::string make_kept(const options &opt, const std::string &path, const std::string &kept, const std::string &translator, unsigned at_once) {
    if (const llvm::StringRef parent = llvm::sys::path::parent_path(kept); !parent.empty())
        if (const std::error_code error = llvm::sys::fs::create_directories(parent, true, llvm::sys::fs::perms(0755)))
            return parent.str() + " cannot be made: " + error.message();
    remove_stopped(kept);
    work_folder folder;
    std::string wrong = folder.make(kept);
    if (wrong.empty())
        wrong = in_folder(opt, path, kept, translator, at_once, folder.path);
    remove_stopped(kept);                             // one that was stopped a moment ago may only now have ended
    return wrong;
}

}  // namespace p18
