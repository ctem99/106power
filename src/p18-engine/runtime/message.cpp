// What the engine says when it cannot go on, and what the compiler asks for by name. For the runtime of every guest.
#include "message.h"

#include "system.h"

namespace p18 {

message &message::operator<<(const char *text) {
    while (*text && length < sizeof line - 1)
        line[length++] = *text++;
    return *this;
}

message &message::operator<<(u64 number) {
    char digits[21];
    u32 at = sizeof digits - 1;
    digits[at] = 0;
    do
        digits[--at] = char('0' + number % 10);
    while (number /= 10);
    return *this << digits + at;
}

message &message::operator<<(hex number) {
    char digits[19];
    u32 at = sizeof digits - 1;
    digits[at] = 0;
    do
        digits[--at] = "0123456789abcdef"[number.value & 15];
    while (number.value >>= 4);
    digits[--at] = 'x';
    digits[--at] = '0';
    return *this << digits + at;
}

void message::write(u64 file) const {
    message whole = *this;
    whole.line[whole.length++] = '\n';
    system_write(file, reinterpret_cast<u64>(whole.line), whole.length);
}

void message::end() const {
    write(2);
    system_exit(ended_by_engine);
}

message say() {
    message m;
    m << "p18: ";
    return m;
}

extern "C" {

// for the compiler

void *memcpy(void *to, const void *from, unsigned long count) {
    u8 *t = static_cast<u8 *>(to);
    const u8 *f = static_cast<const u8 *>(from);
    for (; count >= 8; count -= 8, t += 8, f += 8)
        *reinterpret_cast<u64 *>(t) = *reinterpret_cast<const u64 *>(f);
    while (count--)
        *t++ = *f++;
    return to;
}

void *memset(void *to, int value, unsigned long count) {
    u8 *t = static_cast<u8 *>(to);
    while (count--)
        *t++ = u8(value);
    return to;
}

}  // extern "C"

}  // namespace p18
