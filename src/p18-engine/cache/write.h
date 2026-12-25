// The making of a kept file (format.h).
#pragma once
#include <string>

#include "elf/elf.h"
#include "lift/lift.h"

namespace p18 {

// Translates the program in the file `path` into the kept file `kept`. The regions are made in parts (parts.h), each by a
// process of `translator`, this program itself, called with --entries and --part, no more than `at_once` at the same time
// when that is not 0. The file is written into a new folder beside `kept` (folder.h) and renamed when it is whole. Returns
// what went wrong, "" when nothing.
std::string make_kept(const options &opt, const std::string &path, const std::string &kept, const std::string &translator, unsigned at_once);

// The tables in the object with --entries: of the regions, lookup_entry (state.h); of the pages with code, guest_code_page, and
// the numbers of the regions on them, u32 (runtime/program.h).
constexpr char entries_section[] = "p18entries", pages_section[] = "p18pages", page_regions_section[] = "p18numbers";

}  // namespace p18
