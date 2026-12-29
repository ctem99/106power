// The finder of a program's code, which translates what it finds.
//
// Code is found by going where it goes: from the entry along jumps and calls, by the frame of the translator, and from each
// address in the code or the data that looks like one of code. What is reached the first way is code for certain, the rest
// is a guess: it may be a number, and what is made of it then never runs.
// Each place where the runtime may have to go on gets a region:
//   - the entry, the target of each direct call, the instruction after each system call, and the guesses: a whole region,
//     with all that is reached from there by jumps;
//   - the instruction after each call. It is asked for only when the host's stack was dropped or the program came back
//     another way than by returning, so a region from there ends where another one begins, and the program's whole code is
//     not made again for every call. The targets of jump tables get such regions too, for these to end at.
#pragma once
#include <map>
#include <set>

#include "arm64/frame.h"
#include "elf.h"
#include "lift/lift.h"
#include "object.h"

namespace p18 {

struct translation {
    u64 certain = 0, guessed = 0, after_calls = 0;    // regions
    struct lack { u32 family; bool certain; };        // family: families when it is a whole instruction that lacks
    std::map<u64, lack> untranslated;                 // the instructions no family did, by address
    std::set<u64> open_jumps;                         // indirect jumps of which no target is known before the program runs
};

// A share of the program's regions, for one of `count` objects that are made at the same time and linked together.
struct program_part {
    u64 number = 0, count = 1;
    bool entries = false;                             // for a kept file (cache/write.h): with part 0 only the tables of the regions
    bool none = false;                                // no region is made: the JIT makes them all
};

// Writes the regions of the program, or a part of them, into the module, and with part 0 p18_program, which is all of it that
// the runtime needs, or the tables alone. The report is of the whole program.
translation translate(llvm::Module &module, options opt, const elf_program &program, const program_part &part = {});
translation translate(llvm::Module &module, arm64::options opt, const elf_program &program, const program_part &part = {});

}  // namespace p18
