#include "translate.h"

#include <llvm/ADT/StringExtras.h>

#include <deque>

#include "../cache/write.h"
#include "../runtime/program.h"

namespace p18 {

namespace {

// What the search for code asks of a guest: whether an address can be that of an instruction, what looks like an address of the
// program in its code, and what an instruction says about other code, before it is translated. `search` is the finder below.
struct x86_guest {
    using options = p18::options;
    using frame = p18::frame;
    using insn = p18::insn;
    static constexpr u64 grain = 1;

    template <class F> static void hook(options &opt, F look) {
        opt.first = [look](frame &f, const insn &i) { look(f, i); return outcome::not_translated; };
    }

    // What looks like a lea of an address relative to the instruction, 8D and a ModRM byte of mod 0 and rm 5.
    template <class F> static void places(const elf_segment &s, F add) {
        for (u64 at = 0; at + 6 <= s.bytes.size(); at++)
            if (u8(s.bytes[at]) == 0x8D && (u8(s.bytes[at + 1]) & 0xC7) == 5)
                add(s.address + at + 6 + u64(s64(int(u32(number_in(s.bytes, at + 2, 4))))));
    }

    template <class T> static void look(T &search, const frame &f, const insn &i) {
        if (i.op == op_syscall)
            search.want(f.next);
        for (u32 k = 0; k < i.count; k++) {
            const operand &o = i.operands[k];
            if (o.kind == relative) {
                const u64 to = f.next + u64(o.value);
                if (i.op != op_call && !f.holds_code(to))
                    search.want(to);                  // a jump into another segment
                if (i.op == op_call && to != f.next)
                    search.after_calls.insert(f.next);
            } else if (o.kind == immediate) {
                search.guess(u64(o.value));
                if (o.value < 0)
                    search.guess(u32(o.value));       // a register of 32 bits clears the upper half
            } else if (i.op == op_lea && o.kind == memory && o.index == no_register && (o.reg == base_rip || o.reg == no_register)) {
                search.guess(u64(o.value) + (o.reg == base_rip ? f.next : 0));
            }
        }
        if (i.op == op_call && i.operands[0].kind != relative)
            search.after_calls.insert(f.next);
    }

    static u64 number_in(const std::string &bytes, u64 at, u32 size) {
        u64 v = 0;
        for (u32 k = 0; k < size; k++)
            v |= u64{u8(bytes[at + k])} << 8 * k;
        return v;
    }
};

struct arm64_guest {
    using options = arm64::options;
    using frame = arm64::frame;
    using insn = arm64::insn;
    static constexpr u64 grain = 4;

    template <class F> static void hook(options &opt, F look) { opt.first = look; }

    // Addresses made by adr, and by adrp with one of the next instructions, which adds to its register.
    template <class F> static void places(const elf_segment &s, F add) {
        const u64 count = s.bytes.size() / 4;
        auto read = [&](u64 n) {
            insn i;
            arm64::decode(u32(x86_guest::number_in(s.bytes, 4 * n, 4)), &i);
            return i;
        };
        for (u64 n = 0; n < count; n++) {
            const insn i = read(n);
            if (i.exception != none || i.layout != arm64::layout_pcreladdr)
                continue;
            const u64 at = s.address + 4 * n;
            if (i.op == arm64::op_adr) {
                add(at + u64(i.value));
                continue;
            }
            for (u64 k = n + 1; k < count && k < n + 16; k++)
                if (const insn j = read(k); j.exception == none && j.layout == arm64::layout_addsub_imm && j.op == arm64::op_add && j.rn == i.rd)
                    add((at & -4096ull) + u64(i.value) + u64(j.value));
        }
    }

    template <class T> static void look(T &search, const frame &f, const insn &i) {
        const u64 to = f.pc + u64(i.value);
        if (i.op == arm64::op_svc)
            search.want(f.next);
        else if (i.op == arm64::op_bl ? to != f.next : arm64::calls_register(i))
            search.after_calls.insert(f.next);
        else if (i.family == arm64::family_branches && i.layout != arm64::layout_branch_reg && i.op != arm64::op_bl && !f.holds_code(to))
            search.want(to);
        else if (i.op == arm64::op_adr)
            search.guess(to);
    }
};

constexpr u64 most_at_once = 1 << 30;                 // of the program that a frame sees in one piece

template <class guest> class finder {
public:
    finder(llvm::Module &m, const typename guest::options &o, const elf_program &p, const program_part &which) : module(m), opt(o), program(p), part(which) {
        opt.region = [this](u64 at) { return want(at) ? name(at) : std::string(); };
        guest::hook(opt, [this](typename guest::frame &f, const typename guest::insn &i) { guest::look(*this, f, i); });
        opt.tables = &tables;
        opt.places = &places;
        for (const elf_segment &s : program.segments)
            if (program.code_at(s.address))
                guest::places(s, [this](u64 at) { places.insert(at); });
        const elf_segment &last = program.segments.back();
        low = program.segments.front().address;
        const u64 size = last.address + last.bytes.size() - low;
        if (size <= most_at_once) {                   // so that the frame can read jump tables, wherever they are
            image.resize(size);
            for (const elf_segment &s : program.segments)
                image.replace(s.address - low, s.bytes.size(), s.bytes);
        }
    }

    translation run() {
        if (part.none)
            return result;
        want(program.entry);
        for (certain = true; !found.empty();)
            make(next(found));
        certain = false;
        if (guest::grain > 1)                         // arm64 makes an address in two instructions, which `look` does not join
            for (u64 at : places)
                guess(at);
        for (const elf_segment &s : program.segments) // addresses in the data, and in the code for tables that lie there
            for (u64 at = -s.address & 7; at + 8 <= s.bytes.size(); at += 8)
                guess(x86_guest::number_in(s.bytes, at, 8));
        while (!found.empty() || !guesses.empty()) {
            u64 at = next(found.empty() ? guesses : found);
            if (program.code_at(at) && (regions.count(at) || want(at)))
                make(at);
        }
        for (const auto &[at, targets] : tables)      // so that not every region after a call of a function has its whole table
            after_calls.insert(targets.begin(), targets.end());
        opt.cut = [this](u64 at) { return after_calls.count(at) || regions.count(at); };
        for (u64 at : after_calls)
            if (!regions.count(at) && program.code_at(at)) {
                regions[at] = nullptr;
                make(at);
                result.after_calls++;
            }
        while (!found.empty())                        // nothing, as the whole regions went the same ways
            make(next(found));
        for (const auto &[at, targets] : tables)
            if (targets.empty())
                result.open_jumps.insert(at);
        return result;
    }

    std::map<u64, llvm::Function *> regions;          // null until it is made
    std::map<u64, std::set<u64>> on_page;             // by the address of a page, the regions with instructions on it
    std::set<u64> after_calls;

    static std::string name(u64 at) { return "x" + llvm::utohexstr(at, true); }

    static u64 next(std::deque<u64> &list) {
        u64 at = list.front();
        list.pop_front();
        return at;
    }

    // A region that has to be there. False when the program has no code at the address: whoever goes there faults.
    bool want(u64 at) {
        if (at % guest::grain || !program.code_at(at))
            return false;
        if (regions.emplace(at, nullptr).second) {
            found.push_back(at);
            (certain ? result.certain : result.guessed)++;
        }
        return true;
    }

    void guess(u64 at) {
        if (at % guest::grain == 0 && program.code_at(at) && !regions.count(at))
            guesses.push_back(at);
    }

private:

    void make(u64 at) {
        if (regions[at])
            return;
        const elf_segment &s = *program.code_at(at);
        region_frame::code code;
        if (image.empty())
            code = {reinterpret_cast<const u8 *>(s.bytes.data()), u32(std::min<u64>(s.bytes.size(), most_at_once)), s.address};
        else
            code = {reinterpret_cast<const u8 *>(image.data()), u32(image.size()), low, s.address, s.address + s.bytes.size()};
        opt.only_search = made++ % part.count != part.number;      // another object has it
        typename guest::frame f(module, opt, name(at), code, at);
        regions[at] = f.function;
        for (u64 page : f.code_pages)
            on_page[page].insert(at);
        u32 word[most_gone_words];
        const u32 words = gone_code(at, word);
        if (opt.only_search)
            f.function->deleteBody();
        else
            f.function->setPrefixData(llvm::ConstantDataArray::get(module.getContext(), llvm::ArrayRef<u32>(word, words)));
        for (auto [where, family] : f.untranslated)
            result.untranslated.emplace(where, translation::lack{family, certain});
    }

    llvm::Module &module;
    typename guest::options opt;
    const elf_program &program;
    const program_part part;
    u64 made = 0;
    translation result;
    std::string image;                                // the program from its first address on, as the file has it
    u64 low;
    std::deque<u64> found, guesses;
    std::map<u64, std::vector<u64>> tables;
    std::set<u64> places;
    bool certain = true;
};

}  // namespace

template <class guest> static translation translate_all(llvm::Module &module, typename guest::options opt, const elf_program &program, const program_part &part) {
    finder<guest> f(module, opt, program, part);
    translation result = f.run();
    if (part.number)
        return result;

    llvm::LLVMContext &context = module.getContext();
    llvm::Type *i64 = llvm::Type::getInt64Ty(context);
    llvm::PointerType *pointer = llvm::PointerType::get(context, 0);
    auto number = [&](u64 v) -> llvm::Constant * { return llvm::ConstantInt::get(i64, v); };
    auto constant = [&](llvm::Constant *c, const char *name, llvm::GlobalValue::LinkageTypes linkage = llvm::GlobalValue::InternalLinkage) {
        auto *g = new llvm::GlobalVariable(module, c->getType(), true, linkage, c, name);
        g->setAlignment(llvm::Align(16));
        return g;
    };
    auto list = [&](llvm::StructType *type, const std::vector<llvm::Constant *> &all, const char *name) {
        return constant(llvm::ConstantArray::get(llvm::ArrayType::get(type, all.size()), all), name);
    };

    // the structures of runtime/program.h and state.h
    static_assert(sizeof(guest_segment) == 5 * 8 && sizeof(lookup_entry) == 2 * 8 && sizeof(guest_code_page) == 3 * 8 &&
                  sizeof(guest_program) == 12 * 8);
    llvm::StructType *segment = llvm::StructType::get(context, {i64, i64, i64, pointer, i64});
    llvm::StructType *entry = llvm::StructType::get(context, {i64, pointer});
    llvm::StructType *code_page = llvm::StructType::get(context, {i64, i64, i64});
    std::vector<llvm::Constant *> segments, regions, pages;
    std::vector<u32> page_regions;
    std::map<u64, u32> number_of;
    for (const auto &[at, function] : f.regions) {
        number_of[at] = u32(regions.size());
        regions.push_back(llvm::ConstantStruct::get(entry, {number(at), function}));
    }
    for (const auto &[at, those] : f.on_page) {
        pages.push_back(llvm::ConstantStruct::get(code_page, {number(at), number(page_regions.size()), number(those.size())}));
        for (u64 region : those)
            page_regions.push_back(number_of.at(region));
    }
    llvm::GlobalVariable *const tables[] = {list(entry, regions, "p18_regions"), list(code_page, pages, "p18_code_pages"),
                                            constant(llvm::ConstantDataArray::get(context, page_regions), "p18_page_regions")};
    if (part.entries) {
        const char *const sections[] = {entries_section, pages_section, page_regions_section};
        for (u32 k = 0; k < 3; k++) {
            tables[k]->setLinkage(llvm::GlobalValue::ExternalLinkage);      // nothing in the object uses it
            tables[k]->setSection(sections[k]);
        }
        return result;
    }
    for (const elf_segment &s : program.segments)
        segments.push_back(llvm::ConstantStruct::get(segment, {
            number(s.address), number(s.size), number(s.bytes.size()),
            constant(llvm::ConstantDataArray::getString(context, s.bytes, false), "p18_segment"), number(rights_of(s))}));
    constant(llvm::ConstantStruct::getAnon({
        number(program.entry), number(program.headers), number(program.header_size), number(program.header_count),
        number(u64(opt.order)), number(segments.size()), list(segment, segments, "p18_segments"),
        number(regions.size()), tables[0], number(pages.size()), tables[1], tables[2]}), "p18_program", llvm::GlobalValue::ExternalLinkage);
    return result;
}

translation translate(llvm::Module &module, options opt, const elf_program &program, const program_part &part) {
    return translate_all<x86_guest>(module, opt, program, part);
}

translation translate(llvm::Module &module, arm64::options opt, const elf_program &program, const program_part &part) {
    return translate_all<arm64_guest>(module, opt, program, part);
}

}  // namespace p18
