// p18-arm64-bench: makes POWER8 code of the codes of an arm64 batch (tools/p18-engine/arm64/bench.h), for run.c to be linked with.
//
//   p18-arm64-bench [--little] [--order barrier|barrier-strict] [--report FILE] BATCH OBJECT
//
// The object has a64_run, which runs one case. --report: a line for each code that is not translated whole, with the family that lacks.
#include <llvm/Support/raw_ostream.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

#include "../arm64/frame.h"
#include "../object.h"
#include P18_ARM64_BENCH_H

using namespace p18;

[[noreturn]] static void stop(const std::string &why) {
    llvm::errs() << "p18-arm64-bench: " << why << "\n";
    exit(2);
}

int main(int argc, char **argv) {
    arm64::options opt;
    std::string report;
    std::vector<std::string> files;
    for (int k = 1; k < argc; k++) {
        std::string a = argv[k];
        const bool more = k + 1 < argc;
        if (a == "--little")
            opt.little = true;
        else if (a == "--order" && more)
            opt.order = std::string(argv[++k]) == "barrier-strict" ? order::barrier_strict : order::barrier;
        else if (a == "--report" && more)
            report = argv[++k];
        else if (a.rfind("--", 0) != 0)
            files.push_back(a);
        else
            stop("not understood: " + a);
    }
    if (files.size() != 2)
        stop("usage: p18-arm64-bench [--little] [--order ORDER] [--report FILE] BATCH OBJECT");
    std::ifstream in(files[0], std::ios::binary);
    a64_file head;
    if (!in.read(reinterpret_cast<char *>(&head), sizeof head) || memcmp(head.magic, A64_BATCH, 8))
        stop(files[0] + " is no batch");
    std::vector<a64_code> codes(head.codes);
    if (!in.read(reinterpret_cast<char *>(codes.data()), std::streamsize(codes.size() * sizeof(a64_code))))
        stop(files[0] + " is too short");

    llvm::LLVMContext context;
    std::unique_ptr<llvm::Module> module = new_module(context, opt);
    llvm::PointerType *pointer = llvm::PointerType::get(context, 0);
    auto constant = [&](llvm::Constant *c, const std::string &n, llvm::GlobalValue::LinkageTypes linkage = llvm::GlobalValue::InternalLinkage) {
        return new llvm::GlobalVariable(*module, c->getType(), true, linkage, c, n);
    };
    std::vector<llvm::Constant *> lists;
    std::string told;
    for (u32 n = 0; n < codes.size(); n++) {
        const a64_code &c = codes[n];
        const std::string name = "code" + std::to_string(n);
        const u64 address = a64_address(n), length = 4 * c.count;
        opt.region = [&](u64 at) { return at - address < length && !(at & 3) ? name + "_" + std::to_string((at - address) / 4) : std::string(); };
        std::vector<llvm::Constant *> regions;
        for (u32 k = 0; k < c.count; k++) {
            arm64::frame f(*module, opt, name + "_" + std::to_string(k), {reinterpret_cast<const u8 *>(c.words), u32(length), address}, address + 4 * k);
            regions.push_back(f.function);
            for (auto [at, family] : f.untranslated)
                if (k == 0)
                    told += std::to_string(n) + "\t" + arm64::form_name(c.form) + "\t" + arm64::family_name(family) + "\n";
        }
        lists.push_back(constant(llvm::ConstantArray::get(llvm::ArrayType::get(pointer, regions.size()), regions), name + "_regions"));
    }
    constant(llvm::ConstantArray::get(llvm::ArrayType::get(pointer, lists.size()), lists), "a64_regions", llvm::GlobalValue::ExternalLinkage);
    llvm::Type *i32 = llvm::Type::getInt32Ty(context);
    module->getOrInsertFunction("a64_run", llvm::FunctionType::get(llvm::Type::getVoidTy(context), {pointer, i32, pointer}, false));
    for (const char *n : {"p18_drop_stack", "p18_find", "p18_arm64_trap"})                 // what only routines may ask for
        module->getOrInsertFunction(n, llvm::FunctionType::get(llvm::Type::getVoidTy(context), false));
    new llvm::GlobalVariable(*module, i32, false, llvm::GlobalValue::ExternalLinkage, llvm::ConstantInt::get(i32, 0), "p18_across");
    link_routines(*module, {opt.little ? P18_ARM64_BENCH_LITTLE : P18_ARM64_BENCH_BIG, opt.little ? P18_ARM64_ROUTINES_LITTLE : P18_ARM64_ROUTINES_BIG});
    module->getFunction("a64_run")->setLinkage(llvm::GlobalValue::ExternalLinkage);
    write_object(*module, files[1]);
    if (!report.empty()) {
        std::ofstream out(report);
        out << told;
        if (!out.flush())
            stop(report + " cannot be written");
    }
}
