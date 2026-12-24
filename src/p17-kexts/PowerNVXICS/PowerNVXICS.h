/*
 * PowerNVXICS: POWER8's interrupt controller (XICS) as an IOInterruptController. PowerNVXICS.cpp says how.
 */
#ifndef POWERNVXICS_H
#define POWERNVXICS_H

#include <IOKit/IOCPU.h>
#include <IOKit/IOInterruptController.h>

/* what the kernel's IOInterruptController numbers its vectors with: long in xnu-1228 and in 32 bits, int32_t in a 64-bit
   xnu-1504 (its IOKit/IOInterruptController.h, IOInterruptVectorNumber) */
#if __LP64__
typedef int32_t XICSVectorNumber;
#else
typedef long XICSVectorNumber;
#endif

class org_106power_PowerNVXICS : public IOInterruptController
{
    OSDeclareDefaultStructors(org_106power_PowerNVXICS)

private:
    struct Presenter { UInt32 high, low; };	/* a real address; both 0 where there is none */
    struct Source {
        UInt32 number;				/* the interrupt's number in the machine */
        volatile UInt32 held;			/* taken and not ended: it cannot come again */
        OSData *vector;				/* its place in vectors[], as the kernel's class wants it */
    };

    Presenter *presenters;			/* by thread (PIR) */
    UInt32 presenterCount;
    Source *sources;
    UInt32 sourceCount;
    UInt32 *table;				/* number to place + 1, 0 for empty; open addressing */
    UInt32 tableMask;
    IOCPUInterruptController *platformCPUs;
    void (*volatile signalled)(void);		/* the kernel's handler of signals between threads */
#ifdef __LP64__
    struct Messages { UInt32 first, count; UInt64 bridge; };	/* a bridge's interrupts by message: numbers in the machine */
    enum { kMaxBridges = 32 };

    Messages messages[kMaxBridges];
    UInt32 bridgeCount;
    IOInterruptController *volatile messaged;	/* IOPCIFamily's controller, which has the drivers' handlers */
    const OSSymbol *opalCall;

    void findMessages(void);
    static bool messagedPublished(void *target, void *refCon, IOService *service);
    bool handleMessage(UInt32 number);
#endif

    bool findPresenters(IOService *provider);
    bool findSources(const OSSymbol *name);
    int find(UInt32 number) const;
    bool resolve(IOService *nub, int source);
    void end(UInt32 number);
    static bool cpusPublished(void *target, void *refCon, IOService *service);
    static void joinCPUs(void *argument);
    static void openPresenter(void *presenter);
    static void closePresenter(void *presenter);
    static void sendSignal(void *presenter);

public:
    virtual bool start(IOService *provider);

    virtual IOReturn registerInterrupt(IOService *nub, int source, void *target, IOInterruptHandler handler, void *refCon);
    virtual IOReturn getInterruptType(IOService *nub, int source, int *interruptType);
    virtual IOInterruptAction getInterruptHandlerAddress(void);
    virtual IOReturn handleInterrupt(void *refCon, IOService *nub, int source);
    virtual IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4);

    virtual bool vectorCanBeShared(XICSVectorNumber number, IOInterruptVector *vector);
    virtual int getVectorType(XICSVectorNumber number, IOInterruptVector *vector);
    virtual void enableVector(XICSVectorNumber number, IOInterruptVector *vector);
};

/* the way to ml_install_interrupt_handler, which the kernel gives to no extension: IOCPUInterruptController's
   enableCPUInterrupt makes its handleInterrupt the thread's handler, and here that is PowerNVXICS's */
class org_106power_PowerNVXICSEntry : public IOCPUInterruptController
{
    OSDeclareDefaultStructors(org_106power_PowerNVXICSEntry)

public:
    org_106power_PowerNVXICS *controller;

    virtual IOReturn handleInterrupt(void *refCon, IOService *nub, int source);
};

/* enableCPUInterrupt asks a processor for its number, 0 here, the one that starts the kernel. It is never started */
class org_106power_PowerNVXICSBootCPU : public IOCPU
{
    OSDeclareDefaultStructors(org_106power_PowerNVXICSBootCPU)

public:
    virtual void initCPU(bool boot);
    virtual void quiesceCPU(void);
    virtual kern_return_t startCPU(vm_offset_t start, vm_offset_t argument);
    virtual void haltCPU(void);
    virtual const OSSymbol *getCPUName(void);
};

#endif
