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
    UInt32 windowStart, windowLength;	/* PCI memory, at the same processor address */
    UInt32 reservedPE;
    UInt8 firstBus, lastBus;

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
};

#endif
