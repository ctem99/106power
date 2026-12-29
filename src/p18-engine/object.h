// From LLVM IR to an object file for the host. The calls that differ between LLVM versions stand in object.cpp.
#pragma once
#include <llvm/IR/Module.h>

#include <memory>
#include <string>
#include <vector>

#include "lift/region.h"

namespace p18 {

// An empty module for the host: powerpc64-linux-gnu (big-endian, ELFv1) or powerpc64le-linux-gnu (ELFv2), POWER8.
std::unique_ptr<llvm::Module> new_module(llvm::LLVMContext &context, const region_options &opt);

// Links in what the module asks for of the bitcode files `paths` (the routines), one after the other, as functions of its own.
void link_routines(llvm::Module &module, const std::vector<std::string> &paths);

// Optimizes the module and writes it as an object. Ends the program with a message when a step fails.
void write_object(llvm::Module &module, const std::string &path);

}  // namespace p18
