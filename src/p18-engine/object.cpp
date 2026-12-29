#include "object.h"

#include <llvm/IR/DiagnosticInfo.h>
#include <llvm/IR/DiagnosticPrinter.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Linker/Linker.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/ErrorHandling.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>

namespace p18 {

static std::unique_ptr<llvm::TargetMachine> machine(const llvm::Triple &triple) {
    LLVMInitializePowerPCTargetInfo();
    LLVMInitializePowerPCTarget();
    LLVMInitializePowerPCTargetMC();
    LLVMInitializePowerPCAsmPrinter();
    LLVMInitializePowerPCAsmParser();                    // for the inline assembly
    std::string error;
    const llvm::Target *target = llvm::TargetRegistry::lookupTarget(triple, error);
    if (!target)
        llvm::report_fatal_error(llvm::StringRef(error));
    llvm::TargetOptions options;
    options.MCOptions.ABIName = triple.isLittleEndian() ? "elfv2" : "elfv1";
    options.FunctionSections = true;                     // so that each region can be found in the object by its name
    return std::unique_ptr<llvm::TargetMachine>(
        target->createTargetMachine(triple, "pwr8", "", options, llvm::Reloc::Static, std::nullopt, llvm::CodeGenOptLevel::Default));
}

std::unique_ptr<llvm::Module> new_module(llvm::LLVMContext &context, const region_options &opt) {
    llvm::Triple triple(opt.little ? "powerpc64le-unknown-linux-gnu" : "powerpc64-unknown-linux-gnu");
    auto module = std::make_unique<llvm::Module>("p18", context);
    module->setTargetTriple(triple);
    module->setDataLayout(machine(triple)->createDataLayout());
    // for the routines (routines/routine.h); hidden from other objects by write_object, once they are linked in
    llvm::Type *i32 = llvm::Type::getInt32Ty(context);
    new llvm::GlobalVariable(*module, i32, true, llvm::GlobalValue::ExternalLinkage, llvm::ConstantInt::get(i32, u32(opt.order)), "p18_order");
    return module;
}

void link_routines(llvm::Module &module, const std::vector<std::string> &paths) {
    std::vector<std::string> names;
    for (const std::string &path : paths) {
        llvm::SMDiagnostic wrong;
        std::unique_ptr<llvm::Module> routines = llvm::parseIRFile(path, wrong, module.getContext());
        if (!routines)
            llvm::report_fatal_error(llvm::Twine(path) + ": " + wrong.getMessage());
        if (routines->getDataLayout() != module.getDataLayout())
            llvm::report_fatal_error(llvm::Twine(path) + ": built for another host");
        for (const llvm::GlobalValue &g : routines->global_values())
            if (!g.isDeclaration())
                names.push_back(g.getName().str());
        if (llvm::Linker::linkModules(module, std::move(routines), llvm::Linker::LinkOnlyNeeded))
            llvm::report_fatal_error(llvm::Twine(path) + ": cannot be linked in");
    }
    for (const std::string &n : names)               // after the last file, which may ask for what an earlier one has
        if (llvm::GlobalValue *g = module.getNamedValue(n); g && !g->isDeclaration())
            g->setLinkage(llvm::GlobalValue::InternalLinkage);
}

// What the code generator finds wrong, a constraint of inline assembly for one, it only reports, and goes on without it.
static void refuse(const llvm::DiagnosticInfo *found, void *) {
    if (found->getSeverity() != llvm::DS_Error)
        return;
    std::string text;
    llvm::raw_string_ostream out(text);
    llvm::DiagnosticPrinterRawOStream printer(out);
    found->print(printer);
    llvm::report_fatal_error(llvm::StringRef(text), false);
}

void write_object(llvm::Module &module, const std::string &path) {
    module.getContext().setDiagnosticHandlerCallBack(refuse);
    if (llvm::GlobalVariable *order = module.getNamedGlobal("p18_order"))
        order->setLinkage(llvm::GlobalValue::InternalLinkage);
    for (llvm::Function &f : module)
        if (!f.isDeclaration())
            f.addFnAttr("target-cpu", "pwr8");
    if (llvm::verifyModule(module, &llvm::errs()))
        llvm::report_fatal_error("the module is not valid");
    std::unique_ptr<llvm::TargetMachine> target = machine(module.getTargetTriple());
    {
        llvm::LoopAnalysisManager loops;
        llvm::FunctionAnalysisManager functions;
        llvm::CGSCCAnalysisManager components;
        llvm::ModuleAnalysisManager modules;
        llvm::PassBuilder builder(target.get());
        builder.registerModuleAnalyses(modules);
        builder.registerCGSCCAnalyses(components);
        builder.registerFunctionAnalyses(functions);
        builder.registerLoopAnalyses(loops);
        builder.crossRegisterProxies(loops, functions, components, modules);
        builder.buildPerModuleDefaultPipeline(llvm::OptimizationLevel::O2).run(module, modules);
    }
    std::error_code error;
    llvm::raw_fd_ostream out(path, error, llvm::sys::fs::OF_None);
    if (error)
        llvm::report_fatal_error(llvm::Twine(path) + ": " + error.message());
    llvm::legacy::PassManager emit;
    if (target->addPassesToEmitFile(emit, out, nullptr, llvm::CodeGenFileType::ObjectFile))
        llvm::report_fatal_error("no object files for this target");
    emit.run(module);
    out.close();
    if (out.has_error())
        llvm::report_fatal_error(llvm::Twine(path) + ": " + out.error().message());
}

}  // namespace p18
