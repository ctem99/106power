/*
 * PowerNVXICS: POWER8's interrupt controller (XICS) as an IOInterruptController.
 *
 * The provider is the node /interrupt-controller@0 of the firmware layer (build/openbios-mini/patches/powernv/0014), the
 * interrupt sources of the whole machine. The layer (0031) has given the legacy interrupts of every PCI host bridge their
 * priority and the thread they go to. That thread's presenter, a page of registers near 1 PiB (the nodes
 * interrupt-controller@3ffff,...), gives this driver the number of the interrupt that is there and takes its end back:
 *
 *   XIRR (4), a word: the current priority, below which nothing comes (CPPR), and the number (XISR). Reading it takes the
 *   interrupt and raises the priority to the interrupt's; writing priority and number ends the interrupt and puts the
 *   priority back. Its first byte alone is the priority. MFRR (0xc), a byte: the thread's signal from other threads,
 *   number 2. (skiboot core/interrupts.c lines 22-25, 296-325; Linux arch/powerpc/sysdev/xics/icp-native.c)
 *
 * The registers are reached by real address with cache-inhibited loads and stores of hypervisor state (PowerNVPCI/ci.s).
 *
 * Turning a source off. A source whose interrupt was taken and not ended does not come again. So a source that a driver has
 * disabled is not masked in its bridge: when it comes, it is left taken ("held") and only the priority goes back, so that
 * others get through; enabling it ends it, and it comes again if the device still asks. A driver on a work loop, which
 * disables its level interrupt in the handler and enables it when the work is done, costs one interrupt that way and no
 * access to the bridge. A source nobody has registered is held too, until somebody does.
 *
 * The numbers. A device's IOInterruptSpecifiers has the machine's number and the sense in two cells; the kernel's class
 * takes its vectorData for an index into vectors[]. resolve() puts the index in its place.
 *
 * The thread's handler. The kernel calls what IOCPUInterruptController::enableCPUInterrupt has set for the thread. On Macs
 * the platform's processor driver calls it once the thread is up, and the interrupt controller registers with that
 * driver's controller ("IOPlatformInterruptController"). Apple's MacRISC4CPU waits for a KeyLargo before that and so never
 * comes to it here. So both are done: start() sets the handler for the thread that starts the kernel, and when a processor
 * driver publishes its controller, this driver registers with it for every processor, so that whichever sets the handler
 * last, interrupts arrive here.
 *
 * Signals between threads. A thread writes a priority into the MFRR of another's presenter, which then has the interrupt 2.
 * The driver of the processors, which starts the threads and which the kernel asks for a signal, gets from "xics_signals"
 * the presenter of a thread and three functions for it: open, which the thread itself calls when it is started, send, and
 * close, which it calls before it goes back to the firmware. In exchange it gives the kernel's handler of signals.
 *
 * Messages. On the 64-bit kernel PCI devices may send their interrupts as messages (PowerNVPCI.cpp). The handlers are then with
 * IOPCIFamily's IOPCIMessagedInterruptController, whose vector n is the n-th number of the bridge's "ibm,opal-msi-ranges"; so such
 * a number is no source here but handed on to it. A message is the device's own and says it once, so there is nothing to hold.
 *
 * Not here: messages on the 32-bit kernel; devices' interrupts on more than one thread.
 */
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/OSAtomic.h>
#include <libkern/OSByteOrder.h>
#include "PowerNVXICS.h"

#define super IOInterruptController
OSDefineMetaClassAndStructors(org_106power_PowerNVXICS, IOInterruptController)

#define ICP_XIRR		0x4
#define ICP_MFRR		0xc
#define XISR(xirr)		((xirr) & 0xffffff)
#define CPPR(xirr)		((xirr) >> 24)
#define XISR_SIGNAL		2
#define PRIORITY_ALL		0xff
#define PRIORITY_NONE		0	/* nothing is below it */
#define PRIORITY_SIGNAL		4	/* any below PRIORITY_ALL comes through */

extern "C" {
/* PowerNVPCI/ci.s: one cache-inhibited access of 1, 2, 4 or 8 bytes at the real address high:low */
UInt32 powernv_ci_read(UInt32 high, UInt32 low, int size);
void powernv_ci_write(UInt32 high, UInt32 low, UInt32 dataHigh, UInt32 data, int size);
/* pir.s */
UInt32 powernv_pir(void);
boolean_t ml_set_interrupts_enabled(boolean_t enable);
}

/* what is stored before is seen before what follows */
static inline void sync(void)
{
    __asm__ volatile("sync" : : : "memory");
}

static const UInt32 *cells(IORegistryEntry *node, const char *name, UInt32 *count)
{
    OSData *data = OSDynamicCast(OSData, node->getProperty(name));

    *count = data ? data->getLength() / 4 : 0;
    return *count ? (const UInt32 *)data->getBytesNoCopy() : 0;
}

/* ---- finding what is there --------------------------------------------------------------------------------------------- */

/* the nodes of the presenters: ibm,interrupt-server-ranges has the first thread and their number, reg a page for each, in
   the root's cells: two of address, and one or two of size */
bool org_106power_PowerNVXICS::findPresenters(IOService *provider)
{
    static const char type[] = "PowerPC-External-Interrupt-Presentation";
    IORegistryEntry *root = provider->getParentEntry(gIODTPlane), *node;
    const UInt32 *range, *reg, *count;
    UInt32 rangeCells, regCells, i, pass, end, step = 3;
    OSIterator *nodes;

    if (root) {
        count = cells(root, "#size-cells", &i);
        if (i == 1)
            step = 2 + count[0];
    }
    for (pass = 0; root && pass < 2; pass++) {
        if (!(nodes = root->getChildIterator(gIODTPlane)))
            return false;
        while ((node = OSDynamicCast(IORegistryEntry, nodes->getNextObject()))) {
            OSData *is = OSDynamicCast(OSData, node->getProperty("device_type"));

            if (!is || !is->isEqualTo(type, sizeof(type)))
                continue;
            range = cells(node, "ibm,interrupt-server-ranges", &rangeCells);
            reg = cells(node, "reg", &regCells);
            if (rangeCells < 2 || !regCells)
                continue;
            end = range[0] + range[1];
            if (!pass) {
                if (end > presenterCount)
                    presenterCount = end;
                continue;
            }
            for (i = 0; i < range[1] && step * (i + 1) <= regCells; i++) {
                presenters[range[0] + i].high = reg[step * i];
                presenters[range[0] + i].low = reg[step * i + 1];
            }
        }
        nodes->release();
        if (!presenterCount)
            return false;
        if (!pass) {
            if (!(presenters = (Presenter *)IOMalloc(presenterCount * sizeof(Presenter))))
                return false;
            bzero(presenters, presenterCount * sizeof(Presenter));
        }
    }
    return presenters != 0;
}

int org_106power_PowerNVXICS::find(UInt32 number) const
{
    UInt32 at;

    for (at = number & tableMask; table[at]; at = (at + 1) & tableMask)
        if (sources[table[at] - 1].number == number)
            return table[at] - 1;
    return -1;
}

/* the sources that nodes of the tree name as this controller's: the kernel has worked out every node's interrupts at start
   (IODeviceTreeSupport.cpp IODTMapInterrupts) */
bool org_106power_PowerNVXICS::findSources(const OSSymbol *name)
{
    IORegistryIterator *nodes;
    IORegistryEntry *node;
    UInt32 most = 0, pass, i, at;

    if (!(nodes = IORegistryIterator::iterateOver(gIODTPlane, kIORegistryIterateRecursively)))
        return false;
    for (pass = 0; pass < 2; pass++) {
        nodes->reset();
        while ((node = nodes->getNextObject())) {
            OSArray *controllers = OSDynamicCast(OSArray, node->getProperty(gIOInterruptControllersKey));
            OSArray *specifiers = OSDynamicCast(OSArray, node->getProperty(gIOInterruptSpecifiersKey));

            for (i = 0; controllers && specifiers && i < controllers->getCount(); i++) {
                OSData *data = OSDynamicCast(OSData, specifiers->getObject(i));
                XICSVectorNumber place;
                UInt32 number;

                if (!name->isEqualTo(controllers->getObject(i)) || !data || data->getLength() < 4)
                    continue;
                if (!pass) {
                    most++;
                    continue;
                }
                number = *(const UInt32 *)data->getBytesNoCopy();
                if (find(number) >= 0 || sourceCount == most)
                    continue;
                place = sourceCount;
                sources[place].number = number;
                if (!(sources[place].vector = OSData::withBytes(&place, sizeof(place))) ||
                    !(vectors[place].interruptLock = IOLockAlloc())) {
                    nodes->release();
                    return false;
                }
                for (at = number & tableMask; table[at]; at = (at + 1) & tableMask)
                    ;
                table[at] = ++sourceCount;
            }
        }
        if (pass)
            break;
        if (!most)
            most = 1;
        for (tableMask = 1; tableMask < 2 * most; tableMask <<= 1)
            ;
        sources = (Source *)IOMalloc(most * sizeof(Source));
        vectors = (IOInterruptVector *)IOMalloc(most * sizeof(IOInterruptVector));
        table = (UInt32 *)IOMalloc(tableMask * sizeof(UInt32));
        if (!sources || !vectors || !table) {
            nodes->release();
            return false;
        }
        bzero(sources, most * sizeof(Source));
        bzero(vectors, most * sizeof(IOInterruptVector));
        bzero(table, tableMask * sizeof(UInt32));
        tableMask--;
    }
    nodes->release();
    return true;
}

bool org_106power_PowerNVXICS::start(IOService *provider)
{
    const OSSymbol *name = IODTInterruptControllerName(provider);
    org_106power_PowerNVXICSEntry *entry = new org_106power_PowerNVXICSEntry;
    org_106power_PowerNVXICSBootCPU *cpu = new org_106power_PowerNVXICSBootCPU;
    boolean_t enabled;
    Presenter at;
    UInt32 thread;

    /* nothing is given back when it fails: a machine without its interrupts has no other use for the memory */
    if (!name || !entry || !cpu || !entry->init() || !cpu->init() || !super::start(provider))
        return false;
    if (!findPresenters(provider) || !findSources(name)) {
        IOLog("PowerNVXICS: no presenters or no memory\n");
        return false;
    }
#ifdef __LP64__
    findMessages();
#endif
    /* a processor driver's controller that is there already is joined here, before the first interrupt can come */
    addNotification(gIOPublishNotification, serviceMatching("IOCPUInterruptController"), cpusPublished, this, 0);

    /* The kernel runs on one thread until a processor driver starts others, on the one the layer gave the interrupts to. Its
       handler first, then the priority that lets interrupts through */
    entry->controller = this;
    enabled = ml_set_interrupts_enabled(false);
    thread = powernv_pir();
    at.high = at.low = 0;
    if (thread < presenterCount)
        at = presenters[thread];
    if (at.high || at.low) {
        entry->enableCPUInterrupt(cpu);
        ml_set_interrupts_enabled(false);
        powernv_ci_write(at.high, at.low + ICP_XIRR, 0, PRIORITY_ALL, 1);
    }
    ml_set_interrupts_enabled(enabled);
    if (!at.high && !at.low) {
        IOLog("PowerNVXICS: no presenter for thread 0x%lx\n", (unsigned long)thread);
        return false;
    }

    IOLog("PowerNVXICS: %ld sources, thread 0x%lx takes them at 0x%lx%08lx, %s\n", (long)sourceCount, (unsigned long)thread,
          (unsigned long)at.high, (unsigned long)at.low, name->getCStringNoCopy());
    getPlatform()->registerInterruptController((OSSymbol *)name, this);
    registerService();
    return true;
}

/* ---- a processor driver's controller ----------------------------------------------------------------------------------- */

struct Join {
    org_106power_PowerNVXICS *controller;
    IOCPUInterruptController *cpus;
    int cpu;
};

/* what the kernel's class keeps to itself and its children */
class org_106power_PowerNVXICSPeek : public IOCPUInterruptController
{
public:
    static int count(IOCPUInterruptController *cpus)
    {
        return ((org_106power_PowerNVXICSPeek *)cpus)->numCPUs;
    }
    static bool registered(IOCPUInterruptController *cpus, int cpu)
    {
        return ((org_106power_PowerNVXICSPeek *)cpus)->vectors[cpu].interruptRegistered;
    }
};

/* a thread for each: registerInterrupt enters the handler at once and returns only when every processor is up */
void org_106power_PowerNVXICS::joinCPUs(void *argument)
{
    Join *join = (Join *)argument;
    org_106power_PowerNVXICS *self = join->controller;

    join->cpus->registerInterrupt(self, join->cpu, self, (IOInterruptHandler)self->getInterruptHandlerAddress(), 0);
    IOFree(join, sizeof(*join));
    IOExitThread();
}

/* Returns when the handlers are entered. The kernel's class ignores an interrupt for which it has none, and the interrupt
   then comes again for ever; so a processor driver lets its controller become quiet (waitQuiet) before enableCPUInterrupt */
bool org_106power_PowerNVXICS::cpusPublished(void *target, void *, IOService *service)
{
    org_106power_PowerNVXICS *self = (org_106power_PowerNVXICS *)target;
    IOCPUInterruptController *cpus = OSDynamicCast(IOCPUInterruptController, service);
    Join *join;
    int i, count;

    if (!cpus || self->platformCPUs)
        return true;
    self->platformCPUs = cpus;
    cpus->retain();
    count = org_106power_PowerNVXICSPeek::count(cpus);
    for (i = 0; i < count; i++) {
        if (!(join = (Join *)IOMalloc(sizeof(*join))))
            break;
        join->controller = self;
        join->cpus = cpus;
        join->cpu = i;
        IOCreateThread(joinCPUs, join);
        while (!org_106power_PowerNVXICSPeek::registered(cpus, i))
            IOSleep(1);
    }
    IOLog("PowerNVXICS: joined the processor driver's controller, %d thread(s)\n", i);
    return true;
}

/* ---- the calls of drivers ---------------------------------------------------------------------------------------------- */

/* the place in vectors[] instead of the tree's specifier; false for a number no node of the tree names */
bool org_106power_PowerNVXICS::resolve(IOService *nub, int source)
{
    OSData *data = nub->_interruptSources[source].vectorData;
    int place;

    for (UInt32 i = 0; i < sourceCount; i++)
        if (data == sources[i].vector)
            return true;
    if (!data || data->getLength() < 4 || (place = find(*(const UInt32 *)data->getBytesNoCopy())) < 0) {
        IOLog("PowerNVXICS: %s: interrupt %d is no source of this controller\n", nub->getName(), source);
        return false;
    }
    nub->_interruptSources[source].vectorData = sources[place].vector;
    return true;
}

IOReturn org_106power_PowerNVXICS::registerInterrupt(IOService *nub, int source, void *target, IOInterruptHandler handler,
                                                     void *refCon)
{
    return resolve(nub, source) ? super::registerInterrupt(nub, source, target, handler, refCon) : kIOReturnNoResources;
}

IOReturn org_106power_PowerNVXICS::getInterruptType(IOService *nub, int source, int *interruptType)
{
    return resolve(nub, source) ? super::getInterruptType(nub, source, interruptType) : kIOReturnNoResources;
}

IOInterruptAction org_106power_PowerNVXICS::getInterruptHandlerAddress(void)
{
    return OSMemberFunctionCast(IOInterruptAction, this, &org_106power_PowerNVXICS::handleInterrupt);
}

bool org_106power_PowerNVXICS::vectorCanBeShared(XICSVectorNumber, IOInterruptVector *)
{
    return true;
}

/* the legacy lines of PCI; messages have IOPCIFamily's controller */
int org_106power_PowerNVXICS::getVectorType(XICSVectorNumber, IOInterruptVector *)
{
    return kIOInterruptTypeLevel;
}

/* ends a held interrupt, on whatever thread this is; the thread's priority stays as it is */
void org_106power_PowerNVXICS::end(UInt32 number)
{
    boolean_t enabled = ml_set_interrupts_enabled(false);
    const Presenter *at = &presenters[powernv_pir()];

    sync();
    powernv_ci_write(at->high, at->low + ICP_XIRR, 0, powernv_ci_read(at->high, at->low + ICP_XIRR, 1) << 24 | number, 4);
    ml_set_interrupts_enabled(enabled);
}

void org_106power_PowerNVXICS::enableVector(XICSVectorNumber number, IOInterruptVector *)
{
    if (OSCompareAndSwap(1, 0, (UInt32 *)&sources[number].held))
        end(sources[number].number);
}

/* ---- signals between threads --------------------------------------------------------------------------------------------- */

/* on the thread the presenter is of, once its handler is set: interrupts get through from here on */
void org_106power_PowerNVXICS::openPresenter(void *presenter)
{
    const Presenter *at = (const Presenter *)presenter;

    powernv_ci_write(at->high, at->low + ICP_MFRR, 0, PRIORITY_ALL, 1);
    powernv_ci_write(at->high, at->low + ICP_XIRR, 0, PRIORITY_ALL, 1);
}

/* on the thread the presenter is of, with interrupts off, before it stops: nothing gets through, and no signal is left */
void org_106power_PowerNVXICS::closePresenter(void *presenter)
{
    const Presenter *at = (const Presenter *)presenter;

    powernv_ci_write(at->high, at->low + ICP_XIRR, 0, PRIORITY_NONE, 1);
    powernv_ci_write(at->high, at->low + ICP_MFRR, 0, PRIORITY_ALL, 1);
}

/* on any thread. What was stored before is seen by the one that gets it: powernv_ci_write begins with a sync */
void org_106power_PowerNVXICS::sendSignal(void *presenter)
{
    const Presenter *at = (const Presenter *)presenter;

    powernv_ci_write(at->high, at->low + ICP_MFRR, 0, PRIORITY_SIGNAL, 1);
}

/* "xics_signals": the thread's PIR, the kernel's handler of signals, void *[4] for the presenter, openPresenter, sendSignal,
 * closePresenter */
IOReturn org_106power_PowerNVXICS::callPlatformFunction(const OSSymbol *name, bool wait, void *pir, void *handler, void *result,
                                                        void *p4)
{
    uintptr_t thread = (uintptr_t)pir;
    void **out = (void **)result;

    if (!name || !name->isEqualTo("xics_signals"))
        return super::callPlatformFunction(name, wait, pir, handler, result, p4);
    if (!handler || !out || thread >= presenterCount || (!presenters[thread].high && !presenters[thread].low))
        return kIOReturnBadArgument;
    signalled = (void (*)(void))handler;
    sync();
    out[0] = &presenters[thread];
    out[1] = (void *)openPresenter;
    out[2] = (void *)sendSignal;
    out[3] = (void *)closePresenter;
    return kIOReturnSuccess;
}

#ifdef __LP64__
/* ---- messages ---------------------------------------------------------------------------------------------------------- */

#define OPAL_PCI_MSI_EOI	63		/* skiboot include/opal-api.h */

void org_106power_PowerNVXICS::findMessages(void)
{
    IORegistryIterator *nodes = IORegistryIterator::iterateOver(gIODTPlane, kIORegistryIterateRecursively);
    IORegistryEntry *node;
    const UInt32 *range, *id;
    UInt32 rangeCells, idCells;

    while (nodes && bridgeCount < kMaxBridges && (node = nodes->getNextObject())) {
        range = cells(node, "ibm,opal-msi-ranges", &rangeCells);
        id = cells(node, "ibm,opal-phbid", &idCells);
        if (rangeCells < 2 || idCells < 2)
            continue;
        messages[bridgeCount].first = range[0];
        messages[bridgeCount].count = range[1];
        messages[bridgeCount++].bridge = (UInt64)id[0] << 32 | id[1];
    }
    if (nodes)
        nodes->release();
    opalCall = OSSymbol::withCStringNoCopy("ml_opal_call");
    /* it comes with the first device that can send messages, before that device's driver */
    addNotification(gIOPublishNotification, serviceMatching("IOPCIMessagedInterruptController"), messagedPublished, this, 0);
}

bool org_106power_PowerNVXICS::messagedPublished(void *target, void *, IOService *service)
{
    org_106power_PowerNVXICS *self = (org_106power_PowerNVXICS *)target;
    IOInterruptController *controller = OSDynamicCast(IOInterruptController, service);

    if (controller && !self->messaged) {
        controller->retain();
        self->messaged = controller;
    }
    return true;
}

/* false when the number is no message's. The bridge sends a message's interrupt again only when it is told of the end of this one,
   and then does so by itself when the device has sent another meanwhile */
bool org_106power_PowerNVXICS::handleMessage(UInt32 number)
{
    UInt32 i;
    SInt64 result;

    for (i = 0; i < bridgeCount && number - messages[i].first >= messages[i].count; i++)
        ;
    if (i == bridgeCount)
        return false;
    if (messaged)
        messaged->handleInterrupt(0, 0, (int)(number - messages[i].first));
    sync();
    UInt64 arguments[8] = { messages[i].bridge, number };
    getPlatform()->callPlatformFunction(opalCall, false, (void *)OPAL_PCI_MSI_EOI, arguments, &result, 0);
    return true;
}
#endif

/* ---- an interrupt ------------------------------------------------------------------------------------------------------ */

/* one a call: when another waits, the thread is interrupted again as soon as this one is done */
IOReturn org_106power_PowerNVXICS::handleInterrupt(void *, IOService *, int)
{
    const Presenter *at = &presenters[powernv_pir()];
    UInt32 xirr = powernv_ci_read(at->high, at->low + ICP_XIRR, 4), number = XISR(xirr);
    IOInterruptVector *vector;
    bool hold = true;
    int place;

    if (!number)			/* it was withdrawn on the way */
        return kIOReturnSuccess;
    if (number == XISR_SIGNAL) {
        /* taken back before the kernel looks what it is: one sent from here on interrupts again. Ended before too, since the
           handler may stay in the debugger */
        powernv_ci_write(at->high, at->low + ICP_MFRR, 0, PRIORITY_ALL, 1);
        powernv_ci_write(at->high, at->low + ICP_XIRR, 0, xirr, 4);
        if (signalled)
            signalled();
        return kIOReturnSuccess;
    }
    if ((place = find(number)) < 0) {
#ifdef __LP64__
        if (handleMessage(number)) {
            powernv_ci_write(at->high, at->low + ICP_XIRR, 0, xirr, 4);
            return kIOReturnSuccess;
        }
#endif
        /* left taken for good, so that it cannot stop the machine */
        powernv_ci_write(at->high, at->low + ICP_XIRR, 0, CPPR(xirr), 1);
        IOLog("PowerNVXICS: interrupt 0x%lx, which no node of the tree names\n", (unsigned long)number);
        return kIOReturnSuccess;
    }

    vector = &vectors[place];
    vector->interruptActive = 1;
    sync();
    if (vector->interruptRegistered && !vector->interruptDisabledSoft) {
        vector->handler(vector->target, vector->refCon, vector->nub, vector->source);
        hold = vector->interruptDisabledSoft;
    }
    if (hold) {
        vector->interruptDisabledHard = 1;
        sources[place].held = 1;
        sync();
        /* enabled on another thread before it was marked: nobody else will end it */
        if (vector->interruptRegistered && !vector->interruptDisabledSoft &&
            OSCompareAndSwap(1, 0, (UInt32 *)&sources[place].held)) {
            vector->interruptDisabledHard = 0;
            hold = false;
        }
    }
    sync();				/* the driver's stores to its device before the end */
    if (hold)
        powernv_ci_write(at->high, at->low + ICP_XIRR, 0, CPPR(xirr), 1);
    else
        powernv_ci_write(at->high, at->low + ICP_XIRR, 0, xirr, 4);
    vector->interruptActive = 0;
    return kIOReturnSuccess;
}

/* ---- the thread's handler ---------------------------------------------------------------------------------------------- */

#undef super
#define super IOCPUInterruptController
OSDefineMetaClassAndStructors(org_106power_PowerNVXICSEntry, IOCPUInterruptController)

IOReturn org_106power_PowerNVXICSEntry::handleInterrupt(void *refCon, IOService *nub, int source)
{
    return controller->handleInterrupt(refCon, nub, source);
}

#undef super
#define super IOCPU
OSDefineMetaClassAndStructors(org_106power_PowerNVXICSBootCPU, IOCPU)

void org_106power_PowerNVXICSBootCPU::initCPU(bool)
{
}

void org_106power_PowerNVXICSBootCPU::quiesceCPU(void)
{
}

kern_return_t org_106power_PowerNVXICSBootCPU::startCPU(vm_offset_t, vm_offset_t)
{
    return KERN_FAILURE;
}

void org_106power_PowerNVXICSBootCPU::haltCPU(void)
{
}

const OSSymbol *org_106power_PowerNVXICSBootCPU::getCPUName(void)
{
    return OSSymbol::withCStringNoCopy("boot");
}
