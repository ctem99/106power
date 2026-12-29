// What the engine says, on the standard error or into the report.
#pragma once
#include "../decode/insn.h"

namespace p18 {

constexpr u64 ended_by_engine = 125;                  // the exit status when the engine cannot go on

struct hex { u64 value; };

// A line of texts, numbers and hex{} numbers. say() begins one with "p18: ", end() writes it to the standard error and ends
// the program.
class message {
public:
    message &operator<<(const char *text);
    message &operator<<(u64 number);
    message &operator<<(hex number);
    const char *text() const { return line; }
    void write(u64 file) const;
    [[noreturn]] void end() const;

private:
    char line[2048] = {};
    u64 length = 0;
};
message say();

}  // namespace p18
