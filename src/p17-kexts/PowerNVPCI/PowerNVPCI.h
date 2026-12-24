/*
 * PowerNVPCI: the PCI host bridge of POWER8 (PHB3) as an IOPCIBridge. PowerNVPCI.cpp says how.
 */
#ifndef POWERNVPCI_H
#define POWERNVPCI_H

#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIBridge.h>

class org_106power_PowerNVPCI : public IOPCIBridge
{
    OSDeclareDefaultStructors(org_106power_PowerNVPCI)

private:
    IOSimpleLock *lock;
    UInt32 regsHigh, regsLow;		/* the bridge's registers, a real address */
    UInt32 windowStart, windowLength;	/* PCI memory */
    UInt32 reservedPE;
    UInt8 firstBus, lastBus;

#ifdef __LP64__
    UInt64 number;			/* OPAL's number of the bridge */
    UInt32 firstMessage, messages;	/* the interrupts of its messages: the first one's number in the machine, how many */

    IOReturn message(IOPCIDevice *device, UInt32 vector, UInt32 *words);
#endif

    UInt32 configAccess(IOPCIAddressSpace space, UInt32 offset, int size, bool write, UInt32 data);

protected:
    virtual bool publishNub(IOPCIDevice *nub, UInt32 index);

public:
    virtual bool start(IOService *provider);
    virtual bool configure(IOService *provider);
    virtual void free(void);

    virtual IODeviceMemory *ioDeviceMemory(void);
    virtual UInt32 configRead32(IOPCIAddressSpace space, UInt8 offset);
    virtual void configWrite32(IOPCIAddressSpace space, UInt8 offset, UInt32 data);
    virtual UInt16 configRead16(IOPCIAddressSpace space, UInt8 offset);
    virtual void configWrite16(IOPCIAddressSpace space, UInt8 offset, UInt16 data);
    virtual UInt8 configRead8(IOPCIAddressSpace space, UInt8 offset);
    virtual void configWrite8(IOPCIAddressSpace space, UInt8 offset, UInt8 data);
    virtual IOPCIAddressSpace getBridgeSpace(void);
    virtual UInt8 firstBusNum(void);
    virtual UInt8 lastBusNum(void);
#ifdef __LP64__
    virtual IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4);
#endif
};

#endif
