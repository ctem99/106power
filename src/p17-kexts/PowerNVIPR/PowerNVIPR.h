/*
 * PowerNVIPR: IBM's SAS RAID adapter 1014:034a (57D7 and others) and its volumes, for the 64-bit PowerPC kernel; PowerNVIPR.cpp's
 * head has the rest.
 */
#ifndef POWERNVIPR_H
#define POWERNVIPR_H

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include "iprreg.h"

enum {
    VOLUMES = 15, SLOTS = 64,           /* the volumes offered, and the requests of one that the adapter has at the same time */
    MESSAGES = 4,                       /* the adapter's messages it may send without a question: two of each kind (H 140-143) */
    ADMIN = VOLUMES * SLOTS,            /* the number of the request block for the driver's own commands */
    BLOCKS = ADMIN + 1 + MESSAGES,
    QUEUE = 1016                        /* places in the answer queue, as many as Linux's driver has with one queue (C 143, H 160-165) */
};

/* memory that the adapter reads and writes too, one piece in its addresses */
struct IPRMemory {
    IOBufferMemoryDescriptor *memory;
    IODMACommand *map;
    UInt8 *bytes;
    UInt64 bus;

    bool make(IOMapper *mapper, UInt32 size);
    void drop(void);
};

/* one read, one write, or, without memory, one order to put the volume's cache on the medium */
struct IPRRequest {
    IPRRequest *next;
    IOMemoryDescriptor *memory;
    UInt64 block, blocks;
    bool through;                       /* to the medium, not only to the cache */
    IOStorageCompletion completion;
    IOReturn status;
};

class org_106power_PowerNVIPRDisk;

class org_106power_PowerNVIPR : public IOService
{
    OSDeclareDefaultStructors(org_106power_PowerNVIPR)

    IOPCIDevice *card;
    IOMemoryMap *map;
    IOWorkLoop *workLoop;
    IOCommandGate *gate;
    IOFilterInterruptEventSource *source;
    IOInterruptEventSource *signal;
    IOTimerEventSource *timer;
    volatile UInt8 *registers;
    IPRMemory shared;                   /* the answer queue, the tables, the messages and the blocks from ADMIN on */
    org_106power_PowerNVIPRDisk *disks[VOLUMES];
    UInt32 count;                       /* of the disks */

    UInt32 configuration[64];           /* the card's, for after its self-test, which clears it */
    UInt32 capability, express;         /* where in it the message's and PCI Express's parts are */
    bool line;                          /* interrupts by the line, not by message */
    bool deaf;                          /* or by neither: the timer looks for answers */
    volatile UInt32 heard;              /* interrupts so far */
    volatile UInt32 errors;             /* bits of the interrupt register that stand for a fault, from the interrupt */
    volatile UInt32 armed;              /* the timer runs */

    UInt32 place, turn;                 /* in the answer queue: the next answer, and the toggle bit it has when it is there */
    bool answered;                      /* the block ADMIN is */
    UInt32 told;                        /* the messages that are there, a bit for each */
    UInt32 refused;                     /* messages in succession that ended in an error */
    UInt32 alert;                       /* what starts the adapter */
    bool operating;                     /* had been started once by this driver */
    bool unitCheck;                     /* the adapter has stopped and has left a message about it */
    bool wanted, politely;              /* a reset is to be made; the adapter asked for it and can still take a command */
    bool late;                          /* answers without an interrupt have been logged */
    UInt32 hush;                        /* `heard` at the timer's last tick */

    UInt32 get(UInt32 at) { return OSReadLittleInt32(registers, at); }
    void set(UInt32 at, UInt32 value) { OSWriteLittleInt32(registers, at, value); OSSynchronizeIO(); }
    void set64(UInt32 at, UInt64 value);
    void quiet(UInt32 low);
    void keepConfiguration(void);
    void restoreConfiguration(void);
    bool interruptAt(int index);
    bool hears(void);
    bool listenTo(void);
    bool reset(void);
    bool startAdapter(void);
    void readUnitCheck(void);
    bool introduce(void);
    bool readTable(void);
    bool support(void);
    bool bringUp(bool hard);
    bool bringUpAgain(bool hard);
    void listen(UInt32 which);
    void hear(UInt32 which);
    void logMessage(const UInt8 *message);
    void change(const UInt8 *message);
    UInt32 reap(UInt64 *done);
    UInt32 collect(void);
    UInt32 faults(void);
    void repair(const char *why);
    void work(void);
    IOReturn halt(void);
    static bool interrupt(OSObject *owner, IOFilterInterruptEventSource *);
    static void work(OSObject *owner, IOInterruptEventSource *, int);
    static void tick(OSObject *owner, IOTimerEventSource *);
    static void nothing(OSObject *, IOInterruptEventSource *, int) { }
    static IOReturn halt(OSObject *owner, void *, void *, void *, void *);

public:
    IOMapper *mapper;
    volatile bool running;              /* requests go to the adapter; else they wait. Read with a disk's lock held */

    IOReturn send(const UInt8 *block, UInt64 bus, const org_106power_PowerNVIPRDisk *disk);
    IOReturn ask(const org_106power_PowerNVIPRDisk *disk, UInt8 kind, const UInt8 *command, UInt32 bytes, bool out, UInt32 seconds,
                 UInt32 *code = 0);
    UInt8 *data(void);                  /* of ask() */
    void watch(void);                   /* the timer is to run: the adapter has requests */
    void want(void) { wanted = true; }

    virtual bool start(IOService *provider);
    virtual void free(void);
    virtual void systemWillShutdown(IOOptionBits specifier);
};

/* a volume */
class org_106power_PowerNVIPRDisk : public IOBlockStorageDevice
{
    OSDeclareDefaultStructors(org_106power_PowerNVIPRDisk)

    org_106power_PowerNVIPR *adapter;
    IPRMemory memory;                   /* a request block for each slot */
    IOSimpleLock *lock;                 /* for what follows, to `gone`; never taken in an interrupt */
    IPRRequest *first, **last;
    IPRRequest *requests[SLOTS];
    IODMACommand *commands[SLOTS];
    UInt64 since[SLOTS];                /* when the adapter got it, in milliseconds */
    UInt8 pieces[SLOTS];                /* of memory */
    UInt8 tries[SLOTS], resets[SLOTS];  /* that failed; that it has been through */
    UInt64 taken;                       /* have a request */
    UInt64 active;                      /* the adapter has it */
    UInt64 waiting;                     /* to be sent when the adapter is there again */
    UInt64 later;                       /* to be sent at the timer's next tick */
    UInt64 starting;                    /* its block holds START UNIT, sent for the request in it */
    bool sync;                          /* the next command is to say that the queue goes on */
    bool asleep;                        /* it has wanted START UNIT since the last reset */
    bool gone;

    UInt64 blocks;
    UInt32 blockSize;
    bool cached, through;               /* the volume has a write cache; it takes writes that go through it */
    bool dropped;                       /* a reset came while it had one, and no flush has said so yet; with the lock */
    bool writable, protect;             /* may be written to; the adapter says that it may not */
    UInt64 next;                        /* when those in `later` are sent */
    char vendor[9], product[17], revision[5], name[12];

    bool getReady(void);
    bool askCache(void);
    void tryFlush(void);
    void describe(void);
    void order(int slot);
    IOReturn build(int slot);
    IOReturn issue(int slot);
    IOReturn add(IOMemoryDescriptor *memory, UInt64 block, UInt64 count, bool toMedium, IOStorageCompletion *completion);
    void pump(void);
    IOReturn finish(int slot, IOReturn status);
    IPRRequest *unload(int slot, IOReturn status, IPRRequest *others);
    void answer(IPRRequest *list);
    static void wake(void *target, void *parameter, IOReturn status, UInt64);

public:
    UInt32 number;                      /* the volume is 0:2:number, as Linux names it */
    UInt32 handle;                      /* the adapter's for it, another one after each reset */
    UInt64 device, lun;                 /* by these it is the same volume after a reset */
    bool seen;
    bool ofAIX;                         /* it begins as a disk of AIX does */

    static org_106power_PowerNVIPRDisk *withEntry(org_106power_PowerNVIPR *adapter, UInt32 number, const UInt8 *entry);
    static bool forbidden(UInt32 number);
    bool prepare(org_106power_PowerNVIPR *adapter, UInt32 number, const UInt8 *entry);
    void take(const UInt8 *entry);
    bool identify(void);
    void decide(const char *named, bool moved);
    const char *mayNot(const UInt8 *command, UInt32 bytes) const;
    const char *called(void) const { return name; }
    bool isGone(void) const { return gone; }

    void hold(void);
    void ended(UInt64 done);
    void cacheAgain(void);
    void recover(bool works);
    void resume(void);
    bool tick(bool *late);
    void lose(const char *why);

    virtual void free(void);
    virtual IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks, IOStorageAttributes *attributes,
                                      IOStorageCompletion *completion);
    virtual IOReturn doEjectMedia(void) { return kIOReturnUnsupported; }
    virtual IOReturn doFormatMedia(UInt64) { return kIOReturnUnsupported; }
    virtual UInt32 doGetFormatCapacities(UInt64 *capacities, UInt32 capacitiesMaxCount) const;
    virtual IOReturn doLockUnlockMedia(bool) { return kIOReturnUnsupported; }
    virtual IOReturn doSynchronizeCache(void);
    virtual char *getVendorString(void) { return vendor; }
    virtual char *getProductString(void) { return product; }
    virtual char *getRevisionString(void) { return revision; }
    virtual char *getAdditionalDeviceInfoString(void) { return name; }
    virtual IOReturn reportBlockSize(UInt64 *size) { *size = blockSize; return kIOReturnSuccess; }
    virtual IOReturn reportEjectability(bool *is) { *is = false; return kIOReturnSuccess; }
    virtual IOReturn reportLockability(bool *is) { *is = false; return kIOReturnSuccess; }
    virtual IOReturn reportMaxValidBlock(UInt64 *block) { *block = blocks - 1; return kIOReturnSuccess; }
    virtual IOReturn reportMediaState(bool *present, bool *changed) { *present = true; *changed = false; return kIOReturnSuccess; }
    virtual IOReturn reportPollRequirements(bool *required, bool *expensive) { *required = *expensive = false; return kIOReturnSuccess; }
    virtual IOReturn reportRemovability(bool *is) { *is = false; return kIOReturnSuccess; }
    virtual IOReturn reportWriteProtection(bool *is) { *is = !writable; return kIOReturnSuccess; }
    virtual IOReturn getWriteCacheState(bool *enabled) { *enabled = cached; return kIOReturnSuccess; }
    virtual IOReturn setWriteCacheState(bool) { return kIOReturnUnsupported; }
};

#endif
