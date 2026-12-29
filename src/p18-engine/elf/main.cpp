// p18-program: translates a static x86-64 or arm64 Linux program, all of it, into an object for ppc64 Linux.
//
//   p18-program [--little] [--order barrier|barrier-strict|sao] [--part K/N | --no-regions] PROGRAM OBJECT
//   p18-program --kept [--little] [--order barrier|barrier-strict|sao] [--jobs N] PROGRAM FILE
//
// Linked at engine_base (runtime/program.h) with runtime-big.o or runtime-little.o, which the build makes beside this tool (for an
// arm64 program with arm64-runtime-big.o or arm64-runtime-little.o, which have no JIT: --no-regions and --kept are x86-64's),
// the object is a program that does what PROGRAM does; tools/p18-engine/static.sh does both. --little: for a little-endian
// host (ELFv2). --order: how plain accesses keep x86's order (order.h), barrier when not given. --part: the object gets the
// K-th of N parts of the program, 1 to N, and all N are linked together, so that they can be made at the same time.
// Part 1 prints how many regions were made, each instruction that is not translated, where a program that comes to one ends,
// and each indirect jump with no target known, for which the JIT makes a region if none begins there. --no-regions: the object
// has the program alone, and the JIT makes all code when it runs.
//
// --kept: makes the file with which p18-run (cache/open.cpp) starts the program without translating it, in parts, each a
// process with --entries: its object then has no copy of the program. As many parts are made at the same time as there are
// processors and memory for (cache/parts.h), but no more than N. --maker: ends when the process of this number, which
// started it, has ended.
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>

#include "../cache/parts.h"
#include "../cache/write.h"
#include "translate.h"

using namespace p18;

[[noreturn]] static void stop(const std::string &why) {
    llvm::errs() << "p18-program: " << why << "\n";
    exit(2);
}

int main(int argc, char **argv) {
    options opt;
    program_part part;
    std::vector<std::string> files;
    bool kept = false;
    unsigned jobs = 0;
    for (int k = 1; k < argc; k++) {
        const std::string a = argv[k];
        if (a == "--little") {
            opt.little = true;
        } else if (a == "--order" && k + 1 < argc) {
            const std::string o = argv[++k];
            if (o != "barrier" && o != "barrier-strict" && o != "sao")
                stop("no order " + o);
            opt.order = o == "sao" ? order::sao : o == "barrier-strict" ? order::barrier_strict : order::barrier;
        } else if (a == "--part" && k + 1 < argc) {
            const auto [number, count] = llvm::StringRef(argv[++k]).split('/');
            if (number.getAsInteger(10, part.number) || count.getAsInteger(10, part.count) || part.number < 1 || part.number > part.count)
                stop(std::string("no part ") + argv[k]);
            part.number--;
        } else if (a == "--no-regions") {
            part.none = true;
        } else if (a == "--entries") {
            part.entries = true;
        } else if (a == "--maker" && k + 1 < argc) {
            int maker;
            if (llvm::StringRef(argv[++k]).getAsInteger(10, maker))
                stop(std::string("no process: ") + argv[k]);
            end_with(maker);
        } else if (a == "--kept") {
            kept = true;
        } else if (a == "--jobs" && k + 1 < argc) {
            if (llvm::StringRef(argv[++k]).getAsInteger(10, jobs) || !jobs)
                stop(std::string("no number of parts: ") + argv[k]);
        } else if (a.rfind("--", 0) != 0) {
            files.push_back(a);
        } else {
            stop("not understood: " + a);
        }
    }
    if (files.size() != 2)
        stop("usage: p18-program [--little] [--order barrier|barrier-strict|sao] [--part K/N | --no-regions] PROGRAM OBJECT\n"
             "       p18-program --kept [--little] [--order barrier|barrier-strict|sao] [--jobs N] PROGRAM FILE");
    if (kept) {
        const std::string self = llvm::sys::fs::getMainExecutable(argv[0], reinterpret_cast<void *>(&main));
        if (const std::string wrong = make_kept(opt, files[0], files[1], self, jobs); !wrong.empty())
            stop(wrong);
        return 0;
    }
    llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> file = llvm::MemoryBuffer::getFile(files[0]);
    if (!file)
        stop(files[0] + " cannot be read: " + file.getError().message());
    elf_program program;
    if (const std::string wrong = read_elf((*file)->getBuffer().str(), &program); !wrong.empty())
        stop(files[0] + ": " + wrong);

    llvm::LLVMContext context;
    std::unique_ptr<llvm::Module> module = new_module(context, opt);
    translation t;
    if (program.arm64) {
        if (opt.order == order::sao || part.none)
            stop(files[0] + " is for arm64: not with --order sao or --no-regions");
        arm64::options arm;
        static_cast<region_options &>(arm) = opt;
        t = translate(*module, arm, program, part);
        link_routines(*module, {opt.little ? P18_ARM64_ROUTINES_LITTLE : P18_ARM64_ROUTINES_BIG});
    } else {
        t = translate(*module, opt, program, part);
        link_routines(*module, {opt.little ? P18_ROUTINES_LITTLE : P18_ROUTINES_BIG});
    }
    const u32 all_families = program.arm64 ? u32{arm64::families} : u32{families};
    write_object(*module, files[1]);
    if (part.number)
        return 0;

    u64 certain = 0;
    for (const auto &[at, lack] : t.untranslated)
        certain += lack.certain;
    llvm::outs() << "regions: " << t.certain << " of code the program goes to, " << t.guessed << " at addresses its code or data has, "
                 << t.after_calls << " after calls\n"
                 << "instructions not translated: " << certain << ", and " << t.untranslated.size() - certain << " in guessed regions only\n"
                 << "indirect jumps with no target known: " << t.open_jumps.size() << "\n";
    for (const auto &[at, lack] : t.untranslated)
        llvm::outs() << "not translated: 0x" << llvm::utohexstr(at, true) << " " << (lack.family >= all_families ? "not whole" : program.arm64 ? arm64::family_name(lack.family) : family_name(lack.family))
                     << (lack.certain ? "" : " (guessed)") << "\n";
    for (u64 at : t.open_jumps)
        llvm::outs() << "no target known: 0x" << llvm::utohexstr(at, true) << "\n";
}
