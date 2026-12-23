/*
 * PowerNVPower: switches a POWER8 machine off and starts it again through OPAL.
 *
 * It sits on the device tree's /ibm,opal. When Mac OS X shuts down or restarts, the kernel has unmounted its volumes and calls
 * IOPlatformExpert::haltRestart, which goes to PE_halt_restart (xnu-1228.15.4 iokit/Kernel/IOPlatformExpert.cpp line 273). On a
 * Macintosh the driver of the power manager sets that; here it is OPAL_CEC_POWER_DOWN and OPAL_CEC_REBOOT. OPAL only sends the
 * request to the service processor (skiboot hw/ipmi/ipmi-power.c), and the message goes out while OPAL_POLL_EVENTS is called.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>

/* skiboot include/opal-api.h */
#define OPAL_CEC_POWER_DOWN	5
#define OPAL_CEC_REBOOT		6
#define OPAL_POLL_EVENTS	10
#define OPAL_SUCCESS		0
#define OPAL_BUSY			-2
#define OPAL_BUSY_EVENT		-12

#define WAIT		10		/* ms between two calls */
#define WAITS		2000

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

/* Comes back only when the machine stays on. IODelay, not IOSleep: a debugger can be the caller */
int org_106power_PowerNVPower::haltRestart(unsigned int type)
{
    UInt32 token = type == kPERestartCPU ? OPAL_CEC_REBOOT : OPAL_CEC_POWER_DOWN;
    SInt64 result = OPAL_BUSY, polled;

    if (type != kPERestartCPU && type != kPEHaltCPU)
        return -1;
    for (int i = 0; i < WAITS; i++) {
        if (result == OPAL_BUSY || result == OPAL_BUSY_EVENT)
            opal(token, &result);
        opal(OPAL_POLL_EVENTS, &polled);
        IODelay(WAIT * 1000);
    }
    IOLog("PowerNVPower: OPAL call %u gave %d and the machine is still on\n", (unsigned int)token, (int)result);
    return -1;
}
