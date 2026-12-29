// The guest's program in memory (image.cpp).
#pragma once
#include "program.h"
#include "system.h"

namespace p18 {

extern guest_program program;                         // the one that runs

constexpr u64 guest_page = 4096;
enum : u64 { may_read = 1, may_write = 2, may_run = 4 };          // rights as a guest's mprotect has them: asm-generic/mman-common.h

void map_program(u64 page);                           // its segments, `page` being the host's
// The stack with the arguments, the variables and the auxiliary vector; returns the pointer to it. The features are AT_HWCAP and AT_HWCAP2.
u64 make_stack(const start_values &, const char *platform, u64 features, u64 more_features);
void note_area(u64 from, u64 to, u64 rights, bool shared);        // the runtime's: called for each piece of memory that is made here

}  // namespace p18
