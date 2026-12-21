// The part of the sample in C: a sum over a block of memory the kernel gives.
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
// Fills a block of COUNT words from the kernel's allocator with 1..COUNT under a lock, gives it back and returns the sum
// divided by 3; 0 when the kernel gives no block or no lock.
uint64_t sample_sum(uint32_t count);
#ifdef __cplusplus
}
#endif
