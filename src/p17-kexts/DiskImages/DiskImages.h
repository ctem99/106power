/* The disk of an image: the classes, and what a program and the kext say to each other. DiskImages.cpp tells how it works. */
#ifndef DISKIMAGES_H
#define DISKIMAGES_H

#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <kern/thread.h>
#include <sys/kauth.h>
#include <sys/vnode.h>

enum {
    BLOCK = 512,                        /* bytes */
    MOST = 0x20000,                     /* bytes in one request: what the program's buffer holds */
    MOST_TEXT = 0x10000,                /* bytes of an image's property list */
    SPARES = 128                        /* requests a disk has without asking for memory */
};

/* The structures of the calls: packed, big-endian, addresses of 64 bits from programs of 32 bits too. */
enum { MAKE = 0xbeeffeedU, REQUEST = 0x4279726fU, REPLY = 0x6e48616eU };
enum { IN_KERNEL = 1 };                 /* a flag of HDIXCreate */
enum { READ = 1, WRITE = 2, FLUSH = 6, IDLE = 7 };
enum { GOING = 0x25, NO_DRIVE = 0x6b }; /* results of their own: the disk goes away; no drive in the kernel for this image */

struct HDIXCreate {
    UInt32 signature, flags;
    UInt64 address, size;               /* of the property list */
    UInt8 unused[0xe8];
} __attribute__ ((packed));

struct HDIXCommand {
    UInt32 signature, command;
    UInt64 block, blocks, cookie;
    UInt64 address, size;               /* of the data, in the program */
} __attribute__ ((packed));

struct HDIXReply {
    HDIXCommand of;                     /* blocks: those that were done */
    UInt32 result;
} __attribute__ ((packed));

typedef char HDIXSizes[sizeof(HDIXCreate) == 0x100 && sizeof(HDIXCommand) == 0x30 && sizeof(HDIXReply) == 0x34 ? 1 : -1];

/* one read, write or flush of the disk */
struct HDIXRequest {
    HDIXRequest *next;
    IOMemoryDescriptor *memory;
    IOStorageCompletion completion;
    UInt32 command;
    bool spare;                         /* one of the disk's own SPARES */
    UInt64 block, blocks;               /* still to be done */
    UInt64 done;                        /* bytes */
    UInt64 cookie, lent;                /* while a program has it: its name, and the blocks it was given to do */
};

/* some memory of a program, wired and seen by the kernel for as long as this object is there */
class org_106power_HDIXBuffer : public OSObject
{
    OSDeclareDefaultStructors(org_106power_HDIXBuffer)

    IOMemoryDescriptor *memory;
    IOMemoryMap *map;
    bool wired;
    UInt64 address, size;

public:
    static org_106power_HDIXBuffer *at(UInt64 address, UInt64 size, IOReturn *status);
    virtual void free(void);
    UInt8 *bytes(UInt64 from, UInt64 count);
};

class IOHDIXHDDrive;

class IOHDIXController : public IOService
{
    OSDeclareDefaultStructors(IOHDIXController)

    volatile SInt32 units;

public:
    virtual bool start(IOService *provider);
    IOReturn make(OSDictionary *list, task_t maker, bool inKernel, UInt32 *unit);
    void died(task_t maker);
};

class IOHDIXControllerUserClient : public IOUserClient
{
    OSDeclareDefaultStructors(IOHDIXControllerUserClient)

    IOHDIXController *controller;
    task_t task;                        /* only compared, never used */

public:
    virtual bool initWithTask(task_t owningTask, void *securityToken, UInt32 type, OSDictionary *properties);
    virtual bool start(IOService *provider);
    virtual IOReturn clientClose(void);
    virtual IOReturn clientDied(void);
    virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments, IOExternalMethodDispatch *dispatch,
                                    OSObject *target, void *reference);
};

/* the disk of an image; its subclasses say who does what is asked of it */
class IOHDIXHDDrive : public IOService
{
    OSDeclareAbstractStructors(IOHDIXHDDrive)

    HDIXRequest *spares, *spare;
    HDIXRequest *first, **last;         /* wait to be taken */
    HDIXRequest *lent;                  /* a program has them */
    UInt64 cookie;                      /* the last one given out */
    UInt32 patience;                    /* s without a request until IDLE is said, once; 0: never */
    bool idle, made;

    static void flushed(void *target, void *parameter, IOReturn status, UInt64);

protected:
    IOLock *lock;                       /* for what is above, and `gone` */
    bool gone;                          /* no request comes in or goes out any more */

    HDIXRequest *take(IOReturn *why, int interruptible);
    IOReturn lend(HDIXRequest *request, HDIXCommand *out, UInt64 blocks);
    HDIXRequest *back(UInt64 itsCookie);
    void again(HDIXRequest *request);
    void finish(HDIXRequest *request, IOReturn status);

public:
    UInt64 blocks;
    bool readOnly;

    virtual bool init(OSDictionary *list);
    virtual bool start(IOService *provider);
    virtual bool willTerminate(IOService *provider, IOOptionBits options);
    virtual void free(void);
    virtual void end(void);
    IOReturn activate(void);
    bool is(const char *property) { return getProperty(property) == kOSBooleanTrue; }

    IOReturn add(UInt32 command, IOMemoryDescriptor *memory, UInt64 block, UInt64 count, IOStorageCompletion *completion);
    IOReturn flush(void);
    IOReturn eject(void);
    IOReturn hold(bool medium);
};

/* a program does it, which has opened the drive */
class IOHDIXHDDriveOutKernel : public IOHDIXHDDrive
{
    OSDeclareDefaultStructors(IOHDIXHDDriveOutKernel)

    org_106power_HDIXBuffer *buffer;    /* the program's, for all its requests */

    org_106power_HDIXBuffer *find(UInt64 address, UInt64 size, IOReturn *status);

public:
    task_t maker;                       /* only compared, never used */
    bool taken;                         /* a program has opened it, now or before */

    virtual void end(void);
    IOReturn enlist(const HDIXCommand *in);
    IOReturn get(const HDIXCommand *in, HDIXCommand *out);
    IOReturn reply(const HDIXReply *in);
};

class IOHDIXHDDriveOutKernelUserClient : public IOUserClient
{
    OSDeclareDefaultStructors(IOHDIXHDDriveOutKernelUserClient)

    IOHDIXHDDriveOutKernel *drive;      /* kept until free: a thread may still be in a call when the connection is closed */

    static IOReturn activate(OSObject *target, void *, IOExternalMethodArguments *arguments);
    static IOReturn get(OSObject *target, void *, IOExternalMethodArguments *arguments);
    static IOReturn reply(OSObject *target, void *, IOExternalMethodArguments *arguments);
    static IOReturn enlist(OSObject *target, void *, IOExternalMethodArguments *arguments);

public:
    virtual bool start(IOService *provider);
    virtual IOReturn message(UInt32 type, IOService *provider, void *argument);
    virtual IOReturn clientClose(void);
    virtual void free(void);
    virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments, IOExternalMethodDispatch *dispatch,
                                    OSObject *target, void *reference);
};

/* a thread of the kernel does it, in a file that has the disk's blocks one after another and nothing else */
class IOHDIXHDDriveInKernel : public IOHDIXHDDrive
{
    OSDeclareDefaultStructors(IOHDIXHDDriveInKernel)

    vnode_t file;
    int mode;
    kauth_cred_t user;
    UInt8 *data;

    static void work(void *itself, wait_result_t);
    IOReturn serve(HDIXRequest *request);
    bool openFile(OSDictionary *list);

public:
    virtual bool init(OSDictionary *list);
    virtual bool start(IOService *provider);
    virtual void free(void);
};

/* what IOStorageFamily sees */
class IODiskImageBlockStorageDevice : public IOBlockStorageDevice
{
    OSDeclareDefaultStructors(IODiskImageBlockStorageDevice)

    IOHDIXHDDrive *drive;
    char product[64];

public:
    virtual bool attach(IOService *provider);
    virtual void free(void);

    virtual IOReturn doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks, IOStorageAttributes *attributes,
                                      IOStorageCompletion *completion);
    virtual IOReturn doEjectMedia(void) { return drive->eject(); }
    virtual IOReturn doFormatMedia(UInt64) { return kIOReturnSuccess; }
    virtual UInt32 doGetFormatCapacities(UInt64 *capacities, UInt32 capacitiesMaxCount) const;
    virtual IOReturn doLockUnlockMedia(bool doLock) { return drive->hold(doLock); }
    virtual IOReturn doSynchronizeCache(void) { return drive->flush(); }
    virtual char *getVendorString(void) { return (char *)"Apple"; }
    virtual char *getProductString(void) { return product; }
    virtual char *getRevisionString(void) { return (char *)"10.5v199"; }
    virtual char *getAdditionalDeviceInfoString(void) { return (char *)"[disk image]"; }
    virtual IOReturn reportBlockSize(UInt64 *size) { *size = BLOCK; return kIOReturnSuccess; }
    virtual IOReturn reportEjectability(bool *is) { *is = drive->is("ejectable"); return kIOReturnSuccess; }
    virtual IOReturn reportLockability(bool *is) { *is = drive->is("lockable"); return kIOReturnSuccess; }
    virtual IOReturn reportMaxValidBlock(UInt64 *block) { *block = drive->blocks - 1; return kIOReturnSuccess; }
    virtual IOReturn reportMediaState(bool *present, bool *changed) { *present = *changed = true; return kIOReturnSuccess; }
    virtual IOReturn reportPollRequirements(bool *required, bool *expensive) { *required = *expensive = false; return kIOReturnSuccess; }
    virtual IOReturn reportRemovability(bool *is) { *is = drive->is("removable"); return kIOReturnSuccess; }
    virtual IOReturn reportWriteProtection(bool *is) { *is = drive->readOnly; return kIOReturnSuccess; }
    virtual IOReturn getWriteCacheState(bool *) { return kIOReturnUnsupported; }
    virtual IOReturn setWriteCacheState(bool) { return kIOReturnUnsupported; }
};

#endif
