// The numbers of the system calls of x86-64 Linux, linux_read and so on, and those of its errors the runtime gives itself.
#pragma once
#include "../state.h"

namespace p18 {

enum guest_call : u64 {
#define CALL(n, name) linux_##name = n,
#include "syscalls.inc"
#undef CALL
};
constexpr u64 guest_calls = 512;                      // more than the highest number

// asm-generic/errno-base.h, errno.h; a result is an error's number, negative
constexpr s64 no_such_process = -3, interrupted = -4, no_memory = -12, exists_already = -17, bad_argument = -22, not_a_terminal = -25, no_such_call = -38;

}  // namespace p18
