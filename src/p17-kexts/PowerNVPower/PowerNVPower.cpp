/*
 * PowerNVPower: switches a POWER8 machine off and starts it again through OPAL.
 *
 * It sits on the device tree's /ibm,opal. When Mac OS X shuts down or restarts, the kernel has unmounted its volumes and calls
 * IOPlatformExpert::haltRestart, which goes to PE_halt_restart (xnu-1228.15.4 iokit/Kernel/IOPlatformExpert.cpp line 273). On a
 * Macintosh the driver of the power manager sets that; here it is OPAL_CEC_POWER_DOWN and OPAL_CEC_REBOOT. OPAL only sends the
 * request to the service processor (skiboot hw/ipmi/ipmi-power.c, platforms/ibm-fsp/common.c), and the message goes out while
 * OPAL_POLL_EVENTS is called. OPAL_SYNC_HOST_REBOOT comes first: it ends what the service processor still writes to memory, a record of
 * the error log or a dump. The order is that of Linux (arch/powerpc/platforms/powernv, opal_shutdown, pnv_power_off, pnv_restart).
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>

/* skiboot include/opal-api.h */
#define OPAL_CEC_POWER_DOWN	5
#define OPAL_CEC_REBOOT		6
#define OPAL_POLL_EVENTS	10
#define OPAL_SYNC_HOST_REBOOT	87
#define OPAL_SUCCESS		0
#define OPAL_PARAMETER		-1
#define OPAL_BUSY			-2
#define OPAL_UNSUPPORTED	-7
#define OPAL_BUSY_EVENT		-12

#define WAIT		10		/* ms between two calls */
#define SYNC_WAITS	1000	/* the memory is given up afterwards in any case */
#define AGAIN		1000	/* a request that failed is made again after as many calls */
#define LONG		6000	/* the service processor takes seconds */

class org_106power_PowerNVPower : public IOService
{
    OSDeclareDefaultStructors(org_106power_PowerNVPower)

private:
    static int haltRestart(unsigned int type);

public:
    virtual bool start(IOService *provider);
};

#define super IOService
OSDefineMetaClassAndStructors(org_106power_PowerNVPower, IOService)

static IOPlatformExpert *thePlatform;
static const OSSymbol *theCall;

static bool opal(UInt32 token, SInt64 *result)
{
    UInt64 arguments[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

    return ((IOService *)thePlatform)->callPlatformFunction(theCall, false, (void *)(uintptr_t)token, arguments, result, 0) == kIOReturnSuccess;
}

bool org_106power_PowerNVPower::start(IOService *provider)
{
    SInt64 result;

    if (PE_halt_restart || !super::start(provider))
        return false;
    thePlatform = getPlatform();
    theCall = OSSymbol::withCStringNoCopy("ml_opal_call");
    if (!theCall || !opal(OPAL_POLL_EVENTS, &result)) {
        IOLog("PowerNVPower: this kernel makes no OPAL calls, the machine does not switch itself off\n");
        return false;
    }
    PE_halt_restart = haltRestart;
    registerService();
    return true;
}

/* Comes back only when OPAL cannot do it. Until the machine is off OPAL is polled, which a service processor of the FSP kind takes for the
 * system's sign that it runs. IODelay, not IOSleep: a debugger can be the caller */
int org_106power_PowerNVPower::haltRestart(unsigned int type)
{
    UInt32 token = type == kPERestartCPU ? OPAL_CEC_REBOOT : OPAL_CEC_POWER_DOWN;
    SInt64 result = OPAL_BUSY, polled;

    if (type != kPERestartCPU && type != kPEHaltCPU)
        return -1;
    for (int i = 0; i < SYNC_WAITS && (result == OPAL_BUSY || result == OPAL_BUSY_EVENT); i++) {
        opal(OPAL_SYNC_HOST_REBOOT, &result);
        opal(OPAL_POLL_EVENTS, &polled);
        if (result == OPAL_BUSY || result == OPAL_BUSY_EVENT)
            IODelay(WAIT * 1000);
    }
    result = OPAL_BUSY;
    for (unsigned int i = 0; ; i++) {
        if (result == OPAL_BUSY || result == OPAL_BUSY_EVENT || (result != OPAL_SUCCESS && i % AGAIN == 0))
            opal(token, &result);
        if (result == OPAL_UNSUPPORTED || result == OPAL_PARAMETER)
            break;
        opal(OPAL_POLL_EVENTS, &polled);
        IODelay(WAIT * 1000);
        if (i == LONG)
            IOLog("PowerNVPower: OPAL call %u gave %d and the machine is still on\n", (unsigned int)token, (int)result);
    }
    IOLog("PowerNVPower: OPAL call %u gave %d, the machine stays on\n", (unsigned int)token, (int)result);
    return -1;
}
