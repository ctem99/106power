/*
 * PowerNVAHCI: a SATA controller of the AHCI kind and its disks, for the 64-bit PowerPC kernel; PowerNVAHCI.cpp's head has the rest.
 */
#ifndef POWERNVAHCI_H
#define POWERNVAHCI_H

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/storage/IOBlockStorageDevice.h>

enum { PORTS = 32, SLOTS = 32 };

/* one read, one write, or, without memory, one order to put the disk's cache on the medium */
struct AHCIRequest {
    AHCIRequest *next;
    IOMemoryDescriptor *memory;
    UInt64 block, blocks;
    bool through;                       /* to the medium, not only to the disk's cache */
    IOStorageCompletion completion;
    IOReturn status;
};

class org_106power_PowerNVAHCIDisk;

class org_106power_PowerNVAHCI : public IOService
{
    OSDeclareDefaultStructors(org_106power_PowerNVAHCI)

    IOPCIDevice *card;
    IOMemoryMap *map;
    IOMapper *mapper;
    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *source;
    org_106power_PowerNVAHCIDisk *disks[PORTS];

    bool reset(UInt32 *there);
    static bool interrupt(OSObject *owner, IOFilterInterruptEventSource *);
    static void nothing(OSObject *, IOInterruptEventSource *, int) { }

public:
    volatile UInt8 *registers;
    UInt32 can;                         /* the controller's capabilities, CAP */

    virtual bool start(IOService *provider);
    virtual void free(void);
    IODMACommand *command(bool whole);
};

class org_106power_PowerNVAHCIDisk : public IOBlockStorageDevice
{
    OSDeclareDefaultStructors(org_106power_PowerNVAHCIDisk)

    org_106power_PowerNVAHCI *controller;
    int port;
    volatile UInt8 *registers;
    IOBufferMemoryDescriptor *shared;   /* what the controller reads and writes beside the data */
    IODMACommand *sharedMap;
    UInt8 *structures;
    UInt64 structuresBus;
    IOWorkLoop *workLoop;
    IOInterruptEventSource *source;
    IOTimerEventSource *timer;

    IOSimpleLock *lock;                 /* for what follows, to `gone`; never taken in an interrupt */
    AHCIRequest *first, **last;
    AHCIRequest *requests[SLOTS];
    IODMACommand *commands[SLOTS];
    UInt32 slots;                       /* those this controller has with this disk */
    UInt32 taken;                       /* have a request */
    UInt32 active;                      /* the controller has it */
    UInt32 ready;                       /* to be handed over when the repair is done */
    UInt8 ticks[SLOTS];                 /* of the timer since then */
    bool alone;                         /* the request that runs bears no other beside it */
    bool repairing, armed, gone;

    volatile UInt32 errors;             /* bits of PxIS that stopped the port, from the interrupt */
    UInt64 blocks;
    UInt32 blockSize;
    bool queued, through, cached;
    char product[41], revision[9], serial[21];

    UInt32 get(UInt32 at) { return OSReadLittleInt32(registers, at); }
    void set(UInt32 at, UInt32 value) { OSWriteLittleInt32(registers, at, value); OSSynchronizeIO(); }
    bool until(UInt32 at, UInt32 mask, UInt32 value, UInt32 milliseconds);
    bool stopPort(void);
    bool startPort(void);
    bool resetPort(void);
    bool identify(void);
    void describe(void);
    void order(int slot, bool queue);
    IOReturn build(int slot);
    void issue(int slot);
    bool runAlone(int slot, UInt32 milliseconds);
    IOReturn add(IOMemoryDescriptor *memory, UInt64 block, UInt64 count, bool toMedium, IOStorageCompletion *completion);
    void pump(void);
    IOReturn finish(int slot, IOReturn status);
    AHCIRequest *unload(int slot, IOReturn status, AHCIRequest *others);
    void answer(AHCIRequest *list);
    void collect(void);
    void repair(void);
    static void work(OSObject *owner, IOInterruptEventSource *, int);
    static void tick(OSObject *owner, IOTimerEventSource *);
    static void wake(void *target, void *parameter, IOReturn status, UInt64);

public:
    static org_106power_PowerNVAHCIDisk *atPort(org_106power_PowerNVAHCI *controller, int port);
    bool prepare(org_106power_PowerNVAHCI *controller, int port);
    void interrupt(void);
    virtual void free(void);

    virtual IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks, IOStorageAttributes *attributes,
                                      IOStorageCompletion *completion);
    virtual IOReturn doEjectMedia(void) { return kIOReturnUnsupported; }
    virtual IOReturn doFormatMedia(UInt64) { return kIOReturnUnsupported; }
    virtual UInt32 doGetFormatCapacities(UInt64 *capacities, UInt32 capacitiesMaxCount) const;
    virtual IOReturn doLockUnlockMedia(bool) { return kIOReturnUnsupported; }
    virtual IOReturn doSynchronizeCache(void);
    virtual char *getVendorString(void) { return (char *)""; }
    virtual char *getProductString(void) { return product; }
    virtual char *getRevisionString(void) { return revision; }
    virtual char *getAdditionalDeviceInfoString(void) { return (char *)""; }
    virtual IOReturn reportBlockSize(UInt64 *size) { *size = blockSize; return kIOReturnSuccess; }
    virtual IOReturn reportEjectability(bool *is) { *is = false; return kIOReturnSuccess; }
    virtual IOReturn reportLockability(bool *is) { *is = false; return kIOReturnSuccess; }
    virtual IOReturn reportMaxValidBlock(UInt64 *block) { *block = blocks - 1; return kIOReturnSuccess; }
    virtual IOReturn reportMediaState(bool *present, bool *changed) { *present = true; *changed = false; return kIOReturnSuccess; }
    virtual IOReturn reportPollRequirements(bool *required, bool *expensive) { *required = *expensive = false; return kIOReturnSuccess; }
    virtual IOReturn reportRemovability(bool *is) { *is = false; return kIOReturnSuccess; }
    virtual IOReturn reportWriteProtection(bool *is) { *is = false; return kIOReturnSuccess; }
    virtual IOReturn getWriteCacheState(bool *enabled) { *enabled = cached; return kIOReturnSuccess; }
    virtual IOReturn setWriteCacheState(bool) { return kIOReturnUnsupported; }
};

#endif
