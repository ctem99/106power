/*
 * PowerNVEvents: the interrupts of OPAL, the firmware of an IBM POWER machine, and the machine's power key.
 *
 * It sits on the device tree's /ibm,opal, whose "interrupts" are the sources that OPAL handles itself. When one comes, OPAL is to be
 * told (skiboot doc/opal-api/opal-handle-interrupt.rst), and an event may be pending then. The kernel does both, osfmk/ppc/opal_events.c,
 * by the platform expert's function "opal_events"; this driver only brings the interrupts to it, since a source of the interrupt
 * controller belongs to an IOService.
 *
 * The power key of such a machine leads to its service processor, which sends the request for a shutdown on to OPAL. The kernel
 * asks here whether a user can be asked: with a window server the key comes to it as the power key of a keyboard does, and
 * the login window asks what is to be done.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/hidsystem/IOHIDSystem.h>
#include <IOKit/hidsystem/ev_keymap.h>

/* osfmk/ppc/opal_events.h */
#define OPAL_EVENTS_OPEN		0
#define OPAL_EVENTS_INTERRUPT	1
#define OPAL_EVENTS_POWER_KEY	2

/* IOHIDFamily's IOHIDSystem/IOHIDPrivate.h: a key that is none of a keyboard's */
extern "C" void _DispatchKeyboardSpecialEvent(int key, bool down);

class org_106power_PowerNVEvents : public IOService
{
    OSDeclareDefaultStructors(org_106power_PowerNVEvents)

private:
    static void interrupt(OSObject *target, void *number, IOService *nub, int source);
    static int powerKey(void);

public:
    virtual bool start(IOService *provider);
};

#define super IOService
OSDefineMetaClassAndStructors(org_106power_PowerNVEvents, IOService)

static IOPlatformExpert *thePlatform;
static const OSSymbol *theCall;

static bool events(UInt32 what, uintptr_t argument)
{
    return ((IOService *)thePlatform)->callPlatformFunction(theCall, false, (void *)(uintptr_t)what, (void *)argument, 0, 0) == kIOReturnSuccess;
}

bool org_106power_PowerNVEvents::start(IOService *provider)
{
    OSArray *specifiers = OSDynamicCast(OSArray, provider->getProperty(gIOInterruptSpecifiersKey));
    unsigned int i, taken = 0, count = specifiers ? specifiers->getCount() : 0;

    if (!super::start(provider))
        return false;
    thePlatform = getPlatform();
    theCall = OSSymbol::withCStringNoCopy("opal_events");
    if (!theCall || !events(OPAL_EVENTS_POWER_KEY, (uintptr_t)powerKey)) {
        IOLog("PowerNVEvents: this kernel does not take OPAL's events\n");
        return false;
    }

    for (i = 0; i < count; i++) {
        OSData *data = OSDynamicCast(OSData, specifiers->getObject(i));
        uintptr_t number;

        if (!data || data->getLength() < sizeof(UInt32))
            continue;
        number = *(const UInt32 *)data->getBytesNoCopy();		/* read before the controller puts its own number there */
        if (provider->registerInterrupt(i, this, interrupt, (void *)number) != kIOReturnSuccess)
            continue;
        provider->enableInterrupt(i);
        if (events(OPAL_EVENTS_OPEN, number))
            taken++;
        else
            IOLog("PowerNVEvents: interrupt 0x%x not opened\n", (unsigned int)number);
    }
    IOLog("PowerNVEvents: %u of OPAL's %u interrupts taken\n", taken, count);
    registerService();
    return true;
}

void org_106power_PowerNVEvents::interrupt(OSObject *, void *number, IOService *, int)
{
    events(OPAL_EVENTS_INTERRUPT, (uintptr_t)number);
}

/* On the kernel's thread. The window server is there while its connection, an IOHIDUserClient, is a client of the event system */
int org_106power_PowerNVEvents::powerKey(void)
{
    IOHIDSystem *system = IOHIDSystem::instance();
    OSIterator *clients = system ? system->getClientIterator() : 0;
    OSObject *client;
    int served = 0;

    while (clients && (client = clients->getNextObject()))
        if (!strcmp(client->getMetaClass()->getClassName(), "IOHIDUserClient"))
            served = 1;
    if (clients)
        clients->release();
    if (served) {
        _DispatchKeyboardSpecialEvent(NX_POWER_KEY, true);
        _DispatchKeyboardSpecialEvent(NX_POWER_KEY, false);
    }
    return served;
}
