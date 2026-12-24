// What the files of the runtime share. The runtime is the part of a translated program that is not translated: it lays out
// the guest's memory and stack, goes from region to region, and does what the guest asks of its system. It has no C library
// and is built for a big-endian and for a little-endian host.
#pragma once
#include "program.h"
#include "system.h"

namespace p18 {

constexpr u64 ended_by_engine = 125;                  // the exit status when the engine cannot go on

struct hex { u64 value; };

// Ends the program with "p18: " and the parts, which are texts, numbers and hex{} numbers, on the standard error.
class message {
public:
    message &operator<<(const char *text);
    message &operator<<(u64 number);
    message &operator<<(hex number);
    [[noreturn]] void end();

private:
    char line[256];
    u64 length = 0;
};

const char *call_name(u64 number);                    // of a system call of the guest; null when it has none (syscalls.cpp)

}  // namespace p18
