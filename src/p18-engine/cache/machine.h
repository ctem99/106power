// What the maker of a kept file asks of the machine it runs on. For Linux and Mac OS X.
#pragma once
#include <string>

#include "state.h"

namespace p18 {

// The name of the running system: another one after each start, on each machine, the same in all its containers. "" when it
// has none: a Mac OS X without kern.bootsessionuuid.
std::string running_system();

// The memory that can still be had without swapping, in bytes: what the system has, and under Linux what the limits of the
// control group (version 2) of this process and of the groups around it leave, when that is less. 0 when it is not known.
u64 free_memory();

// The memory that a process has now, in bytes; 0 when it is not known.
u64 memory_of(int process);

// How many threads can run at the same time: those this process may use.
unsigned processors();

}  // namespace p18
