// What the JIT makes of a code of the bench, as assembly in a section of its own for each region, added to `text`: a branch to
// the code shared by all regions as one to the routine it stands for. Returns the family of an instruction that lacks, or
// nothing. `one`: only the region at its start.
#pragma once
#include <string>

#include "../lift/lift.h"

namespace p18 {

std::string jit_listing(const std::string &name, const u8 *bytes, u32 length, u64 address, bool one, const options &, std::string &text);

}  // namespace p18
