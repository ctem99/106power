// p18-bench: hands the engine's regions to the test bench of single instructions, as its state.h asks for them.
//
//   p18-bench [--little] [--order barrier|barrier-strict|sao] [--only FAMILY,...] [--address A] [--report FILE] STEM.codes STEM.o
//
// STEM.codes has one code on each line: hex TAB mnemonic TAB assembly. STEM.o gets p18_routines[], one entry for each
// line in its order, and p18_nroutines; line n's regions are named code<n>_<offset>. A code of one instruction that does
// not jump has one region, any other one for each of its bytes, so that a jump finds one wherever it goes.
// --order: how plain accesses keep x86's order (order.h), barrier when not given.
// --little: for a little-endian host (ELFv2). --only: every other family is
// taken as not made. --address: where the codes lie, 0x04000001 when not given. --report: for each line of STEM.codes
// "translated", or "not translated" and the family that lacks.
// P18_ENGINE=jit before it: the program gets the codes as they are and the JIT, which makes the regions there while it runs.
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/raw_ostream.h>

#include <cstdio>
#include <fstream>

#include "../object.h"
#include "listing.h"

using namespace p18;

#ifdef P18_PROBE
outcome probe(frame &f, const insn &i);              // P18_PROBE's file: instructions a test of the frame does by itself
#endif

[[noreturn]] static void stop(const std::string &why) {
    llvm::errs() << "p18-bench: " << why << "\n";
    exit(2);
}

int main(int argc, char **argv) {
    options opt;
#ifdef P18_PROBE
    opt.first = probe;
#endif
    u64 address = 0x04000001;
    std::string report;
    std::vector<std::string> files;
    for (int k = 1; k < argc; k++) {
        std::string a = argv[k];
        bool more = k + 1 < argc;
        if (a == "--little") {
            opt.little = true;
        } else if (a == "--order" && more) {
            std::string o = argv[++k];
            if (o != "barrier" && o != "barrier-strict" && o != "sao")
                stop("no order " + o);
            opt.order = o == "sao" ? order::sao : o == "barrier" ? order::barrier : order::barrier_strict;
        } else if (a == "--only" && more) {
            opt.lifted = 0;
            llvm::SmallVector<llvm::StringRef> names;
            llvm::StringRef(argv[++k]).split(names, ',');
            for (llvm::StringRef n : names) {
                u32 f = 0;
                while (f < families && n != family_name(f))
                    f++;
                if (f == families)
                    stop("no family " + n.str());
                opt.lifted |= 1u << f;
            }
        } else if (a == "--address" && more) {
            address = std::stoull(argv[++k], nullptr, 0);
        } else if (a == "--report" && more) {
            report = argv[++k];
        } else if (a.rfind("--", 0) != 0) {
            files.push_back(a);
        } else {
            stop("not understood: " + a);
        }
    }
    if (files.size() != 2)
        stop("usage: p18-bench [--little] [--order ORDER] [--only FAMILY,...] [--address A] [--report FILE] STEM.codes STEM.o");
    std::ifstream in(files[0]);
    if (!in)
        stop(files[0] + " cannot be read");

    llvm::LLVMContext context;
    std::unique_ptr<llvm::Module> module = new_module(context, opt);
    llvm::Type *i8 = llvm::Type::getInt8Ty(context), *i32 = llvm::Type::getInt32Ty(context), *i64 = llvm::Type::getInt64Ty(context);
    llvm::PointerType *pointer = llvm::PointerType::get(context, 0);
    llvm::Type *nothing = llvm::Type::getVoidTy(context);
    llvm::FunctionCallee run = module->getOrInsertFunction("p18_bench_run", llvm::FunctionType::get(nothing, {pointer, pointer}, false));
    module->getOrInsertFunction("p18_host_threads", llvm::FunctionType::get(nothing, {pointer}, false));     // what only routines ask for
    llvm::ArrayType *bytes_type = llvm::ArrayType::get(i8, 127);
    llvm::StructType *routine = llvm::StructType::get(context, {i8, bytes_type, pointer});
    llvm::StructType *code_type = llvm::StructType::get(context, {i64, i64, pointer});
    std::vector<llvm::Constant *> table;
    std::string told, line, text;                        // text: the JIT's code, for the report
    const char *engine = getenv("P18_ENGINE");
    const bool jit = engine && std::string(engine) == "jit";

    while (std::getline(in, line)) {
        std::string hex = line.substr(0, line.find('\t')), bytes;
        if (hex.empty() || !llvm::tryGetFromHex(hex, bytes) || bytes.size() > 127)
            stop("not a code: " + line);
        const u8 *code = reinterpret_cast<const u8 *>(bytes.data());
        u32 length = u32(bytes.size());
        std::string name = "code" + std::to_string(table.size());
        insn first;
        decode(code, length, opt.guest, &first);
        bool one = first.exception != more_bytes && (first.length == length || first.length == 0) && first.family != family_control;
        opt.region = [&](u64 at) { return at - address < length ? name + "_" + std::to_string(at - address) : std::string(); };
        std::vector<llvm::Constant *> regions;
        std::string lacks;
        if (jit && !report.empty())
            lacks = jit_listing(name, code, length, address, one, opt, text);
        for (u32 at = 0; at < length && !jit; at++) {
            if (at > 0 && one) {
                regions.push_back(llvm::ConstantPointerNull::get(pointer));
                continue;
            }
            frame f(*module, opt, name + "_" + std::to_string(at), {code, length, address}, address + at);
            regions.push_back(f.function);
            if (at == 0 && !f.untranslated.empty())
                lacks = f.untranslated[0].second < families ? family_name(f.untranslated[0].second) : "a whole instruction";
        }
        told += lacks.empty() ? "translated\n" : "not translated\t" + lacks + "\n";

        auto constant = [&](llvm::Constant *c, const std::string &n) {
            return new llvm::GlobalVariable(*module, c->getType(), true, llvm::GlobalValue::InternalLinkage, c, n);
        };
        llvm::Constant *list = jit ? constant(llvm::ConstantDataArray::getString(context, bytes, false), name + "_bytes")
                                   : constant(llvm::ConstantArray::get(llvm::ArrayType::get(pointer, length), regions), name + "_regions");
        llvm::Constant *whole = constant(llvm::ConstantStruct::get(code_type, {llvm::ConstantInt::get(i64, address),
                                                                               llvm::ConstantInt::get(i64, length), list}), name + "_code");
        llvm::Function *stub = llvm::Function::Create(llvm::FunctionType::get(nothing, {pointer}, false),
                                                      llvm::Function::InternalLinkage, name, *module);
        llvm::IRBuilder<> ir(llvm::BasicBlock::Create(context, "", stub));
        ir.CreateCall(run, {stub->getArg(0), whole});
        ir.CreateRetVoid();
        bytes.resize(127);
        table.push_back(llvm::ConstantStruct::get(routine, {llvm::ConstantInt::get(i8, length),
                                                            llvm::ConstantDataArray::getString(context, bytes, false), stub}));
    }
    llvm::ArrayType *table_type = llvm::ArrayType::get(routine, table.size());
    new llvm::GlobalVariable(*module, table_type, true, llvm::GlobalValue::ExternalLinkage,
                             llvm::ConstantArray::get(table_type, table), "p18_routines");
    new llvm::GlobalVariable(*module, i32, true, llvm::GlobalValue::ExternalLinkage,
                             llvm::ConstantInt::get(i32, table.size()), "p18_nroutines");

    new llvm::GlobalVariable(*module, i32, false, llvm::GlobalValue::ExternalLinkage, llvm::ConstantInt::get(i32, 0),
                             "p18_across");                  // the runtime's (routines/locked.cpp)
    module->appendModuleInlineAsm(text);
    const char *big = jit ? P18_JIT_BIG : P18_BENCH_BIG, *little = jit ? P18_JIT_LITTLE : P18_BENCH_LITTLE;
    link_routines(*module, {opt.little ? little : big, opt.little ? P18_ROUTINES_LITTLE : P18_ROUTINES_BIG});
    write_object(*module, files[1]);
    if (!report.empty()) {
        std::ofstream out(report);
        out << told;
        if (!out.flush())
            stop(report + " cannot be written");
    }
}
