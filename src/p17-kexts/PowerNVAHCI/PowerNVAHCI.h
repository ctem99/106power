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

class org_106power_PowerNVAHCI;
class org_106power_PowerNVAHCIDisk;
class org_106power_PowerNVAHCIPacket;

/* a port of the controller and the memory it shares with it, for the class of what is at the port */
struct AHCIPort {
    org_106power_PowerNVAHCI *controller;
    int port;
    volatile UInt8 *registers;
    IOBufferMemoryDescriptor *shared;   /* what the controller reads and writes beside the data */
    IODMACommand *sharedMap;
    UInt8 *structures;
    UInt64 structuresBus;

    UInt32 get(UInt32 at) { return OSReadLittleInt32(registers, at); }
    void set(UInt32 at, UInt32 value) { OSWriteLittleInt32(registers, at, value); OSSynchronizeIO(); }
    bool until(UInt32 at, UInt32 mask, UInt32 value, UInt32 milliseconds);
    bool connect(org_106power_PowerNVAHCI *controller, int port, UInt32 bytes);
    void disconnect(void);
    bool stopPort(void);
    bool startPort(void);
    bool resetPort(void);
    bool runAlone(int slot, UInt32 milliseconds);
    bool ask(UInt8 command);
};

class org_106power_PowerNVAHCI : public IOService
{
    OSDeclareDefaultStructors(org_106power_PowerNVAHCI)

    IOPCIDevice *card;
    IOMemoryMap *map;
    IOMapper *mapper;
    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *source;
    org_106power_PowerNVAHCIDisk *disks[PORTS];
    org_106power_PowerNVAHCIPacket *packets[PORTS];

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

class org_106power_PowerNVAHCIDisk : public IOBlockStorageDevice, private AHCIPort
{
    OSDeclareDefaultStructors(org_106power_PowerNVAHCIDisk)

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

    bool identify(void);
    void describe(void);
    void order(int slot, bool queue);
    IOReturn build(int slot);
    void issue(int slot);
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

/* A drive that takes commands in packets, SCSI commands on a SATA cable: a CD or DVD drive. One command runs at a time. It is a
 * provider only and names no class of the SCSI family, so that the disks need no such family to be there. */
class org_106power_PowerNVAHCIPacket : public IOService, private AHCIPort
{
    OSDeclareDefaultStructors(org_106power_PowerNVAHCIPacket)
public:
    enum Outcome { FINE, CHECK, LATE, FAILED, LOST };   /* CHECK: the drive has sense data; LOST: it answers no more */
    typedef void (*Answer)(void *target, void *parameter, Outcome outcome, UInt64 moved);
    struct Command {
        UInt8 bytes[16];
        UInt32 length;                  /* of the packet's bytes */
        IOMemoryDescriptor *memory;     /* or none */
        UInt64 offset, count;           /* of the data in the memory */
        bool write;
        UInt32 milliseconds;            /* 0: as long as it takes */
        void *target, *parameter;
        Answer answer;                  /* is called on the drive's work loop, never by send() itself */
    };
private:
    IOWorkLoop *workLoop;
    IOInterruptEventSource *source;
    IOTimerEventSource *timer;
    IODMACommand *mapping;
    Command command;
    IOSimpleLock *lock;                 /* `issued` and the register that issues change together */
    volatile UInt32 busy;
    volatile UInt32 errors;             /* bits of PxIS that stopped the port, from the interrupt */
    bool mapped, gone;
    bool issued;                        /* the controller has the command, */
    bool refused;                       /* or it never got it */
    UInt32 packetLength;

    bool prepare(org_106power_PowerNVAHCI *controller, int port);
    void describe(void);
    bool build(void);
    void finish(Outcome outcome);
    void work(bool late);
    static void work(OSObject *owner, IOInterruptEventSource *, int);
    static void tick(OSObject *owner, IOTimerEventSource *);
public:
    static org_106power_PowerNVAHCIPacket *atPort(org_106power_PowerNVAHCI *controller, int port);
    void interrupt(void);
    virtual void free(void);
    virtual IOWorkLoop *getWorkLoop(void) const { return workLoop; }
    virtual bool send(const Command *command);  /* false while another one runs */
    virtual UInt32 longest(void) const;         /* bytes a command can move */
};

#endif
