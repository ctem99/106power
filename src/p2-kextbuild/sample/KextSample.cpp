// The kext tests/p2/kextload.sh loads to show that what kext.sh builds runs: a driver that matches IOResources by a
// personality of its own, calls the kernel's C and C++ functions from where the kernel puts it, allocates and takes a lock.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include "work.h"

class org_106power_KextSample : public IOService {
    OSDeclareDefaultStructors(org_106power_KextSample)
    IOLock *lock;
    uint32_t starts;
public:
    virtual bool init(OSDictionary *properties = 0);
    virtual void free();
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
};

#define super IOService
OSDefineMetaClassAndStructors(org_106power_KextSample, IOService)

bool org_106power_KextSample::init(OSDictionary *properties)
{
    if (!super::init(properties))
        return false;
    lock = IOLockAlloc();
    return lock != 0;
}

void org_106power_KextSample::free()
{
    if (lock)
        IOLockFree(lock);
    super::free();
}

bool org_106power_KextSample::start(IOService *provider)
{
    if (!super::start(provider))
        return false;
    IOLockLock(lock);
    starts++;
    IOLockUnlock(lock);

    uint64_t sum = sample_sum(1000);            // 500500 / 3 = 166833
    OSNumber *number = OSNumber::withNumber(sum, 64);
    if (!number)
        return false;
    bool set = setProperty("Sum", number);
    number->release();
    // the kernel's IOLog lies this far from this kext's own code
    IOLog("KextSample: start on %s: sum %u, property %s, code at 0x%08x, IOLog at 0x%08x\n", provider->getName(),
          (unsigned)sum, set ? "set" : "not set", (unsigned)(uintptr_t)&sample_sum, (unsigned)(uintptr_t)&IOLog);
    registerService();
    return true;
}

void org_106power_KextSample::stop(IOService *provider)
{
    IOLog("KextSample: stop after %u start\n", (unsigned)starts);
    super::stop(provider);
}
