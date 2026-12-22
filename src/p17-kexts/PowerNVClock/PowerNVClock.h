/*
 * PowerNVClock: the machine's clock, which OPAL keeps, as Mac OS X's. PowerNVClock.cpp says how.
 */
#ifndef POWERNVCLOCK_H
#define POWERNVCLOCK_H

#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <kern/thread_call.h>
#include "opalclock.h"

class org_106power_PowerNVClock : public IOService
{
    OSDeclareDefaultStructors(org_106power_PowerNVClock)

private:
    OPALClock clock;
    IOLock *lock;				/* one user of the clock at a time */
    IOSimpleLock *newsLock;		/* for what follows */
    UInt32 newDate;				/* the date to be set, */
    uint64_t newDateAt;		/* and the uptime at which it was right */
    thread_call_t writer;

    UInt32 dateNow(void);
    void write(void);
    static void writeDate(thread_call_param_t self, thread_call_param_t unused);
    static int readWrite(unsigned int options, long *seconds);

public:
    virtual IOService *probe(IOService *provider, SInt32 *score);
    virtual bool start(IOService *provider);
    virtual void free(void);
};

#endif
