#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "work.h"

uint64_t sample_sum(uint32_t count)
{
    uint64_t sum = 0;
    uint32_t i, *block = (uint32_t *)IOMalloc(count * sizeof(*block));
    IOLock *lock = IOLockAlloc();

    if (block && lock) {
        IOLockLock(lock);
        for (i = 0; i < count; i++)
            block[i] = i + 1;
        for (i = 0; i < count; i++)
            sum += block[i];
        IOLockUnlock(lock);
        sum /= 3;       // a 64-bit division: __udivdi3 of libcc_kext.a
    }
    if (lock)
        IOLockFree(lock);
    if (block)
        IOFree(block, count * sizeof(*block));
    return sum;
}
