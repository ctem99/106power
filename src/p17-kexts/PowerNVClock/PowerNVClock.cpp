/*
 * PowerNVClock: the machine's clock, which OPAL keeps, as Mac OS X's.
 *
 * It sits on the device tree's /ibm,opal and wants the node rtc below it, by which skiboot says that it serves a clock
 * (hw/ipmi/ipmi-rtc.c, hw/fsp/fsp-rtc.c; the firmware layer hands it on when it is compatible with ibm,opal-rtc). The
 * kernel's side is the way Apple's clock drivers go (xnu-1228.15.4 ApplePlatformExpert.cpp lines 120-160):
 * PE_read_write_time_of_day points at a function that reads or sets the clock, in seconds from the start of 1904, and the
 * resource IORTC says that it does. The kernel waits up to 30 seconds for that resource before it reads the date
 * (IOStartIOKit.cpp line 65), so this driver belongs into the package the kernel is started with.
 *
 * The date is read on the caller's thread. It is set with interrupts off (osfmk/kern/clock.c, clock_set_calendar_microtime),
 * where nothing may sleep, and OPAL takes some hundredths of a second: a thread call does it, for the time that has come by then,
 * and reads the clock to see that it was taken. The registry shows the last one: "Date set" and "Date read back".
 */
#include "PowerNVClock.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <pexpert/pexpert.h>

#define FROM_1904_TO_1970	2082844800U
#define APART				2		/* s: the BMC and the kernel each cut off a part of a second */

static org_106power_PowerNVClock *theClock;

#define super IOService
OSDefineMetaClassAndStructors(org_106power_PowerNVClock, IOService)

IOService *org_106power_PowerNVClock::probe(IOService *provider, SInt32 *score)
{
    IORegistryEntry *node = provider->childFromPath("rtc", gIODTPlane);

    if (!node)
        return 0;
    node->release();
    return super::probe(provider, score);
}

bool org_106power_PowerNVClock::start(IOService *provider)
{
    UInt32 date = 0;
    SInt64 result;

    if (theClock || !super::start(provider))
        return false;
    lock = IOLockAlloc();
    newsLock = IOSimpleLockAlloc();
    writer = thread_call_allocate(writeDate, this);
    if (!lock || !newsLock || !writer || !clock.init(getPlatform()))
        return false;
    result = clock.read(&date);
    /* a clock that cannot be read is still the machine's: the kernel is not to wait for another */
    if (result == OPALCLOCK_NO_CALL)
        IOLog("PowerNVClock: this kernel makes no OPAL calls, the date is not known\n");
    else if (result == OPAL_SUCCESS)
        IOLog("PowerNVClock: OPAL's clock says %u s after 1970\n", (unsigned int)date);
    else
        IOLog("PowerNVClock: OPAL's clock cannot be read: %d\n", (int)result);

    theClock = this;
    PE_read_write_time_of_day = readWrite;
    publishResource("IORTC", this);
    registerService();
    return true;
}

void org_106power_PowerNVClock::free(void)
{
    clock.free();
    if (writer)
        thread_call_free(writer);
    if (newsLock)
        IOSimpleLockFree(newsLock);
    if (lock)
        IOLockFree(lock);
    super::free();
}

/* The date to be set as it is now, from the time that has gone by since */
UInt32 org_106power_PowerNVClock::dateNow(void)
{
    uint64_t now, at, passed;
    UInt32 date;
    IOInterruptState state = IOSimpleLockLockDisableInterrupt(newsLock);

    date = newDate;
    at = newDateAt;
    IOSimpleLockUnlockEnableInterrupt(newsLock, state);
    clock_get_uptime(&now);
    absolutetime_to_nanoseconds(now - at, &passed);
    return date + (UInt32)(passed / 1000000000ULL);
}

void org_106power_PowerNVClock::write(void)
{
    UInt32 set = 0, is = 0, should = 0;
    SInt64 result = OPAL_SUCCESS;
    bool right = false;

    IOLockLock(lock);
    for (int i = 0; i < 2 && !right; i++) {
        set = dateNow();
        result = clock.write(set);
        if (result != OPAL_SUCCESS)
            continue;
        result = clock.read(&is);
        should = dateNow();
        right = result == OPAL_SUCCESS && is + APART >= should && is <= should + APART;
    }
    IOLockUnlock(lock);
    setProperty("Date set", set, 32);
    setProperty("Date read back", is, 32);
    if (result != OPAL_SUCCESS)
        IOLog("PowerNVClock: OPAL's clock was not set: %d\n", (int)result);
    else if (!right)
        IOLog("PowerNVClock: OPAL's clock was set to %u and says %u\n", (unsigned int)should, (unsigned int)is);
}

void org_106power_PowerNVClock::writeDate(thread_call_param_t self, thread_call_param_t)
{
    ((org_106power_PowerNVClock *)self)->write();
}

int org_106power_PowerNVClock::readWrite(unsigned int options, long *seconds)
{
    org_106power_PowerNVClock *me = theClock;
    UInt32 date;
    SInt64 result;

    if (options == kPEReadTOD) {
        IOLockLock(me->lock);
        result = me->clock.read(&date);
        IOLockUnlock(me->lock);
        if (result != OPAL_SUCCESS) {
            if (result != OPALCLOCK_NO_CALL)
                IOLog("PowerNVClock: OPAL's clock cannot be read: %d\n", (int)result);
            return -1;
        }
        *seconds = (long)(date + FROM_1904_TO_1970);
    } else {
        IOInterruptState state = IOSimpleLockLockDisableInterrupt(me->newsLock);
        me->newDate = (UInt32)*seconds - FROM_1904_TO_1970;
        clock_get_uptime(&me->newDateAt);
        IOSimpleLockUnlockEnableInterrupt(me->newsLock, state);
        thread_call_enter(me->writer);
    }
    return 0;
}
