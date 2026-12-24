// The regions of a program in parts, each translated by a process of its own, as many at the same time as the machine has
// processors and memory for.
#pragma once
#include <string>
#include <vector>

#include "state.h"

namespace p18 {

struct part_work {
    std::string translator;                           // p18-program
    std::vector<std::string> options;                 // for each part, beside those that name it
    std::string input, folder;                        // the program, and where the objects go
    u64 code;                                         // bytes of the program's segments with code
    unsigned at_once;                                 // no more parts at the same time; 0: as many as there are processors
};

// Makes the objects of all parts and returns what went wrong, "" when nothing. The number of parts follows from the program
// alone, so that the kept file does not depend on the machine's state.
std::string make_parts(const part_work &work, std::vector<std::string> *objects);

// In the process of a part: ends it soon after `maker`, the process that started it, has ended.
void end_with(int maker);

}  // namespace p18
