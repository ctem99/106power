/*
 * DiskImages: the disks of disk images, for the 64-bit PowerPC kernel. Apple's IOHDIXController is closed and exists for ppc and i386
 * alone. hdiutil, DiskImages.framework and the program diskimages-helper of Mac OS X 10.5 find here the classes, properties and calls
 * they use; what is inside is written anew.
 *
 * How a disk comes and goes. The helper gives the controller a property list with the image's path and size and gets a unit number. It
 * opens the drive of that number, registers its buffer and activates the drive: a block storage device appears, and with it the disk.
 * From then on a thread of the helper asks for a request, does it in the image's file, whatever that file's format, and replies. When
 * the disk is ejected, the thread is told that it goes away. When the helper dies, its connection is closed and the disk ends.
 *
 * How a request goes. Any thread hands one in (IOHDIXHDDrive::add) and it waits in the drive's queue. A thread that does the work takes
 * it out. At each moment a request is either in the queue, or lent to the program, under a cookie, or in the hands of the one thread
 * that took it from there; only that thread touches its memory or ends it. end() therefore needs nobody's help: it marks the drive,
 * ends what is in the queue and what is lent, and wakes all who sleep; a thread that has one in its hands sees the mark when it is
 * done. After the mark no request comes in, so none is left waiting.
 *
 * What a program says is not believed: sizes, addresses, cookies and numbers of blocks are checked. Data goes between the disk's
 * memory and the program's buffer in one copy; the buffer is wired and the kernel sees it at an address of its own, so no copy can meet
 * a page that is not there.
 *
 * The helper is what frees memory when the system pages to a file on such a disk. So a request does not wait for memory: the drive has
 * SPARES of its own, and only beyond them asks for more.
 *
 * An image can also be attached without a program (hdiutil attach -kernel): a thread of the kernel reads and writes its file. That is
 * for files which are the disk's blocks and nothing else, hdiutil's "read/write" type.
 *
 * Not here: images of other types without a program, a root disk from an image, a word to the program before and after sleep.
 */
#include "DiskImages.h"

#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <libkern/c++/OSUnserialize.h>
#include <kern/clock.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/mount.h>
#include <sys/proc.h>
#include <sys/syslimits.h>
#include <sys/vnode_if.h>

extern "C" void bsd_set_dependency_capable(task_t task);

/* ---------------------------------------------------------------- a program's memory */

OSDefineMetaClassAndStructors(org_106power_HDIXBuffer, OSObject)

/* that of the program that is calling */
org_106power_HDIXBuffer *org_106power_HDIXBuffer::at(UInt64 address, UInt64 size, IOReturn *status)
{
    org_106power_HDIXBuffer *buffer;

    *status = kIOReturnBadArgument;
    if (!address || !size || size > MOST || address + size < address)
        return 0;
    *status = kIOReturnNoMemory;
    if (!(buffer = OSTypeAlloc(org_106power_HDIXBuffer)) || !buffer->init()) {
        OSSafeRelease(buffer);
        return 0;
    }
    buffer->address = address;
    buffer->size = size;
    if ((buffer->memory = IOMemoryDescriptor::withAddressRange(address, size, kIODirectionInOut, current_task()))
            && !(*status = buffer->memory->prepare())) {
        buffer->wired = true;
        if ((buffer->map = buffer->memory->map()))
            return buffer;
        *status = kIOReturnVMError;
    }
    buffer->release();
    return 0;
}

void org_106power_HDIXBuffer::free(void)
{
    OSSafeRelease(map);
    if (wired)
        memory->complete();
    OSSafeRelease(memory);
    OSObject::free();
}

/* where the kernel sees that part of it; 0 when it is not all inside */
UInt8 *org_106power_HDIXBuffer::bytes(UInt64 from, UInt64 count)
{
    if (from < address || from - address > size || count > size - (from - address))
        return 0;
    return (UInt8 *)map->getVirtualAddress() + (from - address);
}

/* ---------------------------------------------------------------- the controller */

OSDefineMetaClassAndStructors(IOHDIXController, IOService)

bool IOHDIXController::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;
    setProperty("vendor", "Apple");
    setProperty("Vendor Name", "Apple");
    setProperty("model", "Disk Image Driver for MacOS X");
    setProperty("Product Name", "Disk Image Driver for MacOS X");
    setProperty("revision", "10.5v199");        /* of the kext whose interface this is: hdiutil shows it */
    setProperty("Product Revision Level", "10.5v199");
    setProperty(kIOUserClientClassKey, "IOHDIXControllerUserClient");
    registerService();
    return true;
}

static bool isTrue(OSDictionary *list, const char *key, bool otherwise)
{
    OSBoolean *value = OSDynamicCast(OSBoolean, list->getObject(key));

    if (!value)
        list->setObject(key, value = otherwise ? kOSBooleanTrue : kOSBooleanFalse);
    return value->isTrue();
}

/* makes the drive of an image from its property list, which becomes the drive's properties */
IOReturn IOHDIXController::make(OSDictionary *list, task_t maker, bool inKernel, UInt32 *unit)
{
    OSData *path = OSDynamicCast(OSData, list->getObject("image-path"));
    OSNumber *size = OSDynamicCast(OSNumber, list->getObject("blocksize")), *number, *owner;
    IOHDIXHDDriveOutKernel *program = 0;
    IOReturn status = inKernel ? (IOReturn)NO_DRIVE : kIOReturnInternalError;
    OSCollectionIterator *keys;
    IOHDIXHDDrive *drive;
    bool removable;

    if (!path || !path->getLength() || !size || size->unsigned64BitValue() != BLOCK
            || (!inKernel && !OSDynamicCast(OSNumber, list->getObject("blockcount"))))
        return kIOReturnBadArgument;

    /* what is IOKit's own is not a program's to set */
    if (!(keys = OSCollectionIterator::withCollection(list)))
        return kIOReturnNoMemory;
    while (OSSymbol *key = OSDynamicCast(OSSymbol, keys->getNextObject()))
        if (!strncmp(key->getCStringNoCopy(), "IO", 2)) {
            list->removeObject(key);
            keys->reset();
        }
    keys->release();
    list->removeObject("image-secrets");

    removable = isTrue(list, "removable", true);
    if (!removable && kauth_cred_getuid(kauth_cred_get()))
        return kIOReturnNotPrivileged;
    isTrue(list, "ejectable", removable);
    isTrue(list, "lockable", removable);
    isTrue(list, "autodiskmount", true);
    isTrue(list, "write-protected", true);
    isTrue(list, "eject-upon-logout", true);
    *unit = (UInt32)OSIncrementAtomic(&units) + 1;
    number = OSNumber::withNumber(*unit, 32);
    owner = OSNumber::withNumber(kauth_getruid(), 32);
    if (number && owner) {
        list->setObject("IOUnit", number);
        list->setObject("owner-uid", owner);
    }
    if (inKernel)
        drive = OSTypeAlloc(IOHDIXHDDriveInKernel);
    else
        drive = program = OSTypeAlloc(IOHDIXHDDriveOutKernel);
    if (program)
        program->maker = maker;
    if (number && owner && drive && drive->init(list) && drive->attach(this)) {
        if (drive->start(this)) {
            if (program)
                program->setProperty(kIOUserClientClassKey, "IOHDIXHDDriveOutKernelUserClient");
            drive->registerService(kIOServiceSynchronous);
            status = kIOReturnSuccess;
        } else
            drive->detach(this);
    }
    OSSafeRelease(drive);
    OSSafeRelease(owner);
    OSSafeRelease(number);
    return status;
}

/* a program ended: a drive it made and nobody has opened would stay for ever */
void IOHDIXController::died(task_t maker)
{
    OSIterator *drives = getClientIterator();

    if (!drives)
        return;
    while (OSObject *next = drives->getNextObject()) {
        IOHDIXHDDriveOutKernel *drive = OSDynamicCast(IOHDIXHDDriveOutKernel, next);

        if (drive && drive->maker == maker && !drive->taken)
            drive->terminate();
    }
    drives->release();
}

OSDefineMetaClassAndStructors(IOHDIXControllerUserClient, IOUserClient)

bool IOHDIXControllerUserClient::initWithTask(task_t owningTask, void *securityToken, UInt32 type, OSDictionary *properties)
{
    if (!IOUserClient::initWithTask(owningTask, securityToken, type, properties))
        return false;
    task = owningTask;
    bsd_set_dependency_capable(owningTask);     /* a file system will depend on this program */
    return true;
}

bool IOHDIXControllerUserClient::start(IOService *provider)
{
    return (controller = OSDynamicCast(IOHDIXController, provider)) && IOUserClient::start(provider);
}

IOReturn IOHDIXControllerUserClient::clientClose(void)
{
    terminate();
    return kIOReturnSuccess;
}

IOReturn IOHDIXControllerUserClient::clientDied(void)
{
    if (!isInactive())
        controller->died(task);
    return clientClose();
}

/* whether the kernel can take the list apart again: that is done by recursion, on a stack of 16 KiB or so */
static bool isFlat(const char *text)
{
    int lists = 0;

    for (; (text = strchr(text, '<')); text++)
        if (!strncmp(text, "<dict", 5) || !strncmp(text, "<array", 6) || !strncmp(text, "<set", 4))
            lists++;
    return lists <= 32;
}

/* of the six methods one is in use, the last */
IOReturn IOHDIXControllerUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *arguments, IOExternalMethodDispatch *,
                                                    OSObject *, void *)
{
    const HDIXCreate *in = (const HDIXCreate *)arguments->structureInput;
    OSString *complaint = 0;
    OSObject *list = 0;
    IOReturn status = kIOReturnBadArgument;
    vm_size_t size;
    UInt32 unit;
    char *text;

    if (selector != 5)
        return kIOReturnUnsupported;
    if (!in || arguments->structureInputSize != sizeof(*in) || !arguments->structureOutput
            || arguments->structureOutputSize != sizeof(unit) || in->signature != MAKE || !in->address || !in->size
            || in->size > MOST_TEXT)
        return kIOReturnBadArgument;
    if (isInactive())
        return kIOReturnNotAttached;
    size = in->size;
    if (!(text = (char *)IOMalloc(size + 1)))
        return kIOReturnNoMemory;
    if (!copyin(in->address, text, size)) {
        text[size] = 0;
        list = isFlat(text) ? OSUnserializeXML(text, &complaint) : 0;
    }
    IOFree(text, size + 1);
    if (OSDictionary *dictionary = OSDynamicCast(OSDictionary, list))
        status = controller->make(dictionary, task, in->flags & IN_KERNEL, &unit);
    if (status == kIOReturnSuccess)
        bcopy(&unit, arguments->structureOutput, sizeof(unit));
    OSSafeRelease(list);
    OSSafeRelease(complaint);
    return status;
}

/* ---------------------------------------------------------------- a drive */

OSDefineMetaClassAndAbstractStructors(IOHDIXHDDrive, IOService)

bool IOHDIXHDDrive::init(OSDictionary *list)
{
    OSNumber *number;

    if (!IOService::init(list) || !(number = OSDynamicCast(OSNumber, getProperty("blockcount"))))
        return false;
    blocks = number->unsigned64BitValue();
    readOnly = is("write-protected");
    patience = 300;
    if ((number = OSDynamicCast(OSNumber, getProperty("idle-timeout"))))
        patience = number->unsigned32BitValue();
    if (!blocks || blocks > (UInt64)INT64_MAX / BLOCK || !(lock = IOLockAlloc()) || !(spares = IONew(HDIXRequest, SPARES)))
        return false;
    for (int i = 0; i < SPARES; i++) {
        spares[i].next = spare;
        spare = &spares[i];
    }
    last = &first;
    return true;
}

void IOHDIXHDDrive::free(void)
{
    if (spares)
        IODelete(spares, HDIXRequest, SPARES);
    if (lock)
        IOLockFree(lock);
    IOService::free();
}

bool IOHDIXHDDrive::start(IOService *provider)
{
    if (!IOService::start(provider))
        return false;
    setProperty(kIOPropertyPhysicalInterconnectTypeKey, kIOPropertyPhysicalInterconnectTypeVirtual);
    setProperty(kIOPropertyProductNameKey, "Disk Image");
    return true;
}

/* makes the disk, at the first call */
IOReturn IOHDIXHDDrive::activate(void)
{
    IODiskImageBlockStorageDevice *device;
    IOReturn status = kIOReturnInternalError;
    bool now, before;

    IOLockLock(lock);
    now = !gone;
    before = made;
    made |= now;
    IOLockUnlock(lock);
    if (!now)
        return kIOReturnNotAttached;
    if (before)
        return kIOReturnSuccess;
    device = OSTypeAlloc(IODiskImageBlockStorageDevice);
    if (device && device->init(0) && device->attach(this)) {
        if (device->start(this)) {
            /* what looks for partitions there reads, and it is this thread that may have to serve the read */
            device->registerService(kIOServiceAsynchronous);
            status = kIOReturnSuccess;
        } else
            device->detach(this);
    }
    OSSafeRelease(device);
    if (status) {
        IOLockLock(lock);
        made = false;
        IOLockUnlock(lock);
    }
    return status;
}

/* a request for the disk; its completion is called from another thread, or this one, unless this gives an error */
IOReturn IOHDIXHDDrive::add(UInt32 command, IOMemoryDescriptor *memory, UInt64 block, UInt64 count, IOStorageCompletion *completion)
{
    HDIXRequest *request = 0;

    IOLockLock(lock);
    if (!gone && !spare) {
        IOLockUnlock(lock);
        if (!(request = IONew(HDIXRequest, 1)))
            return kIOReturnNoMemory;
        IOLockLock(lock);
    }
    if (gone) {
        IOLockUnlock(lock);
        if (request)
            IODelete(request, HDIXRequest, 1);
        return kIOReturnNotAttached;
    }
    if (request)
        request->spare = false;
    else {
        request = spare;
        spare = request->next;
        request->spare = true;
    }
    request->next = 0;
    request->memory = memory;
    request->completion = *completion;
    request->command = command;
    request->block = block;
    request->blocks = count;
    request->done = request->cookie = request->lent = 0;
    *last = request;
    last = &request->next;
    IOLockWakeup(lock, &first, true);
    IOLockUnlock(lock);
    return kIOReturnSuccess;
}

/* gives the next request, and sleeps until there is one; none, with the reason, when the drive ends or the sleep is broken off */
HDIXRequest *IOHDIXHDDrive::take(IOReturn *why, int interruptible)
{
    int woken = THREAD_AWAKENED;
    HDIXRequest *request = 0;
    AbsoluteTime until;

    clock_interval_to_deadline(patience, kSecondScale, &until);
    IOLockLock(lock);
    for (;;) {
        if (gone) {
            *why = GOING;
            break;
        }
        if ((request = first)) {
            if (!(first = request->next))
                last = &first;
            idle = false;
            break;
        }
        if (woken == THREAD_INTERRUPTED) {
            *why = KERN_ABORTED;
            break;
        }
        if (woken == THREAD_TIMED_OUT && !idle && spare) {
            idle = true;
            request = spare;
            spare = request->next;
            bzero(request, sizeof(*request));
            request->spare = true;
            request->command = IDLE;
            break;
        }
        woken = patience && !idle ? IOLockSleepDeadline(lock, &first, until, interruptible) : IOLockSleep(lock, &first, interruptible);
    }
    IOLockUnlock(lock);
    return request;
}

/* the program gets that many blocks of it to do; `out`, which has the program's buffer already, says which */
IOReturn IOHDIXHDDrive::lend(HDIXRequest *request, HDIXCommand *out, UInt64 count)
{
    out->signature = REQUEST;
    out->command = request->command;
    out->block = request->block;
    out->blocks = count;
    IOLockLock(lock);
    if (gone) {
        IOLockUnlock(lock);
        finish(request, kIOReturnNotAttached);
        return GOING;
    }
    request->lent = count;
    out->cookie = request->cookie = ++cookie;
    request->next = lent;
    lent = request;
    IOLockUnlock(lock);
    return kIOReturnSuccess;
}

/* takes back what was lent under that cookie */
HDIXRequest *IOHDIXHDDrive::back(UInt64 itsCookie)
{
    HDIXRequest *request, **from;

    IOLockLock(lock);
    for (from = &lent; (request = *from); from = &request->next)
        if (request->cookie == itsCookie) {
            *from = request->next;
            break;
        }
    IOLockUnlock(lock);
    return request;
}

/* what is left of it is the next to be done */
void IOHDIXHDDrive::again(HDIXRequest *request)
{
    IOLockLock(lock);
    if (gone) {
        IOLockUnlock(lock);
        finish(request, kIOReturnNotAttached);
        return;
    }
    if (!(request->next = first))
        last = &request->next;
    first = request;
    IOLockWakeup(lock, &first, true);
    IOLockUnlock(lock);
}

/* never called with the lock: who is told may hand in the next request at once */
void IOHDIXHDDrive::finish(HDIXRequest *request, IOReturn status)
{
    IOStorageCompletion completion = request->completion;
    UInt64 done = request->done;

    if (request->spare) {
        IOLockLock(lock);
        request->next = spare;
        spare = request;
        IOLockUnlock(lock);
    } else
        IODelete(request, HDIXRequest, 1);
    if (completion.action)
        IOStorage::complete(&completion, status, done);
}

/* no request comes in or goes out any more; those there are end now, but for one a thread is copying, which that thread ends */
void IOHDIXHDDrive::end(void)
{
    HDIXRequest *list[2];

    IOLockLock(lock);
    gone = true;
    list[0] = lent;
    list[1] = first;
    lent = first = 0;
    last = &first;
    IOLockWakeup(lock, &first, false);
    IOLockUnlock(lock);
    for (int i = 0; i < 2; i++)
        while (HDIXRequest *request = list[i]) {
            list[i] = request->next;
            finish(request, kIOReturnNotAttached);
        }
}

bool IOHDIXHDDrive::willTerminate(IOService *provider, IOOptionBits options)
{
    end();
    return IOService::willTerminate(provider, options);
}

struct Flush {
    bool done;
    IOReturn status;
};

void IOHDIXHDDrive::flushed(void *target, void *parameter, IOReturn status, UInt64)
{
    IOLock *lock = ((IOHDIXHDDrive *)target)->lock;
    Flush *flush = (Flush *)parameter;

    IOLockLock(lock);
    flush->done = true;
    flush->status = status;
    IOLockWakeup(lock, flush, true);
    IOLockUnlock(lock);
}

/* returns when all that was written is in the image's file */
IOReturn IOHDIXHDDrive::flush(void)
{
    Flush flush = { false, kIOReturnSuccess };
    IOStorageCompletion completion;
    IOReturn status;

    if (readOnly)
        return kIOReturnSuccess;
    completion.target = this;
    completion.action = flushed;
    completion.parameter = &flush;
    if ((status = add(FLUSH, 0, 0, 0, &completion)))
        return status;
    IOLockLock(lock);
    while (!flush.done)
        IOLockSleep(lock, &flush, THREAD_UNINT);
    IOLockUnlock(lock);
    return flush.status;
}

IOReturn IOHDIXHDDrive::eject(void)
{
    if (!is("ejectable"))
        return kIOReturnNotPermitted;
    end();
    terminate(kIOServiceRequired);
    return kIOReturnSuccess;
}

IOReturn IOHDIXHDDrive::hold(bool medium)
{
    if (!is("lockable"))
        return kIOReturnNotPermitted;
    setProperty("ejectable", medium ? kOSBooleanFalse : kOSBooleanTrue);
    return kIOReturnSuccess;
}

/* ---------------------------------------------------------------- a drive a program serves */

OSDefineMetaClassAndStructors(IOHDIXHDDriveOutKernel, IOHDIXHDDrive)

/* the program's buffer, which stays wired until the drive ends */
IOReturn IOHDIXHDDriveOutKernel::enlist(const HDIXCommand *in)
{
    org_106power_HDIXBuffer *its;
    IOReturn status;

    if (!in->address || in->size < BLOCK)
        return kIOReturnBadArgument;
    if (!(its = org_106power_HDIXBuffer::at(in->address, min(in->size, (UInt64)MOST), &status)))
        return status;
    IOLockLock(lock);
    if (gone)
        status = kIOReturnNotAttached;
    else if (buffer)
        status = kIOReturnNotPermitted;
    else {
        buffer = its;
        its = 0;
    }
    IOLockUnlock(lock);
    OSSafeRelease(its);
    return status;
}

/* that memory of the program: the registered buffer, or one only for the caller. The caller releases it */
org_106power_HDIXBuffer *IOHDIXHDDriveOutKernel::find(UInt64 address, UInt64 size, IOReturn *status)
{
    org_106power_HDIXBuffer *its = 0;

    IOLockLock(lock);
    if (buffer && buffer->bytes(address, size)) {
        its = buffer;
        its->retain();
    }
    IOLockUnlock(lock);
    return its ? its : org_106power_HDIXBuffer::at(address, size, status);
}

/* the program's thread sleeps here until the disk wants something */
IOReturn IOHDIXHDDriveOutKernel::get(const HDIXCommand *in, HDIXCommand *out)
{
    UInt64 most = min(in->size, (UInt64)MOST) / BLOCK, address = in->address, size = in->size, count, bytes;
    org_106power_HDIXBuffer *its;
    HDIXRequest *request;
    IOReturn status;

    if (!address || !most)
        return kIOReturnBadArgument;
    status = activate();
    if (status && status != kIOReturnNotAttached)       /* that the drive has ended, take() says */
        return status;
    if (!(its = find(address, most * BLOCK, &status)))
        return status;
    while ((request = take(&status, THREAD_ABORTSAFE))) {
        count = min(request->blocks, most);
        bytes = count * BLOCK;
        if (request->command == WRITE
                && request->memory->readBytes(request->done, its->bytes(address, bytes), bytes) != bytes) {
            finish(request, kIOReturnVMError);
            continue;
        }
        out->address = address;
        out->size = size;
        status = lend(request, out, count);
        break;
    }
    its->release();
    return status;
}

IOReturn IOHDIXHDDriveOutKernel::reply(const HDIXReply *in)
{
    IOReturn result = in->result, status = kIOReturnSuccess;
    UInt64 count = in->of.blocks, address = in->of.address, bytes, copied;
    org_106power_HDIXBuffer *its;
    HDIXRequest *request;

    if (in->of.signature != REPLY || !in->of.cookie)
        return kIOReturnBadArgument;
    if (!(request = back(in->of.cookie)))
        return kIOReturnInternalError;
    if (result || !request->blocks) {                   /* it could not be done, or there are no blocks in it */
        finish(request, result);
        return kIOReturnSuccess;
    }
    if (!count || count > request->lent) {
        finish(request, kIOReturnIOError);
        return kIOReturnBadArgument;
    }
    bytes = count * BLOCK;
    if (request->command == READ) {
        if (!(its = find(address, bytes, &status))) {
            finish(request, kIOReturnIOError);
            return status;
        }
        copied = request->memory->writeBytes(request->done, its->bytes(address, bytes), bytes);
        its->release();
        if (copied != bytes) {
            finish(request, kIOReturnVMError);
            return kIOReturnVMError;
        }
    }
    request->done += bytes;
    request->block += count;
    request->blocks -= count;
    if (request->blocks)
        again(request);
    else
        finish(request, kIOReturnSuccess);
    return kIOReturnSuccess;
}

void IOHDIXHDDriveOutKernel::end(void)
{
    org_106power_HDIXBuffer *its;

    IOHDIXHDDrive::end();
    IOLockLock(lock);
    its = buffer;
    buffer = 0;
    IOLockUnlock(lock);
    OSSafeRelease(its);
}

OSDefineMetaClassAndStructors(IOHDIXHDDriveOutKernelUserClient, IOUserClient)

/* one program has the drive at a time, and only the user who attached the image, or root */
bool IOHDIXHDDriveOutKernelUserClient::start(IOService *provider)
{
    IOHDIXHDDriveOutKernel *its = OSDynamicCast(IOHDIXHDDriveOutKernel, provider);
    OSNumber *owner = its ? OSDynamicCast(OSNumber, its->getProperty("owner-uid")) : 0;
    uid_t user = kauth_getruid();

    if (!owner || (user && user != owner->unsigned32BitValue()) || !IOUserClient::start(provider))
        return false;
    if (!its->open(this)) {
        stop(provider);
        return false;
    }
    its->taken = true;
    its->retain();
    drive = its;
    return true;
}

IOReturn IOHDIXHDDriveOutKernelUserClient::message(UInt32 type, IOService *provider, void *argument)
{
    if ((type == kIOMessageServiceIsTerminated || type == kIOMessageServiceIsRequestingClose) && drive && provider == drive) {
        drive->end();
        if (drive->isOpen(this))
            drive->close(this);
        return kIOReturnSuccess;
    }
    return IOUserClient::message(type, provider, argument);
}

/* also when the program has died */
IOReturn IOHDIXHDDriveOutKernelUserClient::clientClose(void)
{
    if (drive) {
        drive->end();
        if (drive->isOpen(this))
            drive->close(this);
        drive->terminate();
    }
    terminate();
    return kIOReturnSuccess;
}

void IOHDIXHDDriveOutKernelUserClient::free(void)
{
    OSSafeRelease(drive);
    IOUserClient::free();
}

IOReturn IOHDIXHDDriveOutKernelUserClient::activate(OSObject *target, void *, IOExternalMethodArguments *)
{
    return ((IOHDIXHDDriveOutKernelUserClient *)target)->drive->activate();
}

IOReturn IOHDIXHDDriveOutKernelUserClient::get(OSObject *target, void *, IOExternalMethodArguments *arguments)
{
    return ((IOHDIXHDDriveOutKernelUserClient *)target)->drive->get((const HDIXCommand *)arguments->structureInput,
                                                                    (HDIXCommand *)arguments->structureOutput);
}

IOReturn IOHDIXHDDriveOutKernelUserClient::reply(OSObject *target, void *, IOExternalMethodArguments *arguments)
{
    return ((IOHDIXHDDriveOutKernelUserClient *)target)->drive->reply((const HDIXReply *)arguments->structureInput);
}

IOReturn IOHDIXHDDriveOutKernelUserClient::enlist(OSObject *target, void *, IOExternalMethodArguments *arguments)
{
    return ((IOHDIXHDDriveOutKernelUserClient *)target)->drive->enlist((const HDIXCommand *)arguments->structureInput);
}

IOReturn IOHDIXHDDriveOutKernelUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
                                                          IOExternalMethodDispatch *, OSObject *, void *)
{
    /* numbers in, bytes in, numbers out, bytes out: IOUserClient checks them */
    static const IOExternalMethodDispatch methods[] = {
        { activate, 0, 0, 0, 0 },
        { get, 0, sizeof(HDIXCommand), 0, sizeof(HDIXCommand) },
        { reply, 0, sizeof(HDIXReply), 0, 0 },
        { enlist, 0, sizeof(HDIXCommand), 0, 0 }
    };

    if (!drive || selector >= sizeof(methods) / sizeof(methods[0]))
        return kIOReturnUnsupported;
    return IOUserClient::externalMethod(selector, arguments, (IOExternalMethodDispatch *)&methods[selector], this, 0);
}

/* ---------------------------------------------------------------- a drive the kernel serves itself */

OSDefineMetaClassAndStructors(IOHDIXHDDriveInKernel, IOHDIXHDDrive)

/* the image's file, as the user who attaches it may use it */
bool IOHDIXHDDriveInKernel::openFile(OSDictionary *list)
{
    OSData *path = OSDynamicCast(OSData, list->getObject("image-path"));
    OSString *type = OSDynamicCast(OSString, list->getObject("image-type"));
    bool only = list->getObject("write-protected") != kOSBooleanFalse, good = false;
    struct vnode_attr attributes;
    char name[PATH_MAX], tail[4];
    vfs_context_t context;
    OSNumber *count;
    unsigned int length;
    int left = 0;

    length = path ? path->getLength() : 0;
    if (!length || length >= sizeof(name) || !type || !type->isEqualTo("read/write")
            || list->getObject("image-encrypted") == kOSBooleanTrue || !(context = vfs_context_create(0)))
        return false;
    bcopy(path->getBytesNoCopy(), name, length);
    name[length] = 0;
    mode = FREAD | (only ? 0 : FWRITE);
    if (!vnode_open(name, mode | O_NONBLOCK, 0, 0, &file, context)) {
        user = kauth_cred_get();
        kauth_cred_ref(user);
        VATTR_INIT(&attributes);
        VATTR_WANTED(&attributes, va_data_size);
        /* a file with something after the disk's blocks says so in its last 512 bytes */
        if (vnode_isreg(file) && !vnode_getattr(file, &attributes, context) && VATTR_IS_SUPPORTED(&attributes, va_data_size)
                && attributes.va_data_size && !(attributes.va_data_size % BLOCK)
                && !vn_rdwr(UIO_READ, file, tail, sizeof(tail), attributes.va_data_size - BLOCK, UIO_SYSSPACE, IO_NOAUTH, user, &left, 0)
                && !left && bcmp(tail, "koly", sizeof(tail))
                && (count = OSNumber::withNumber(attributes.va_data_size / BLOCK, 64))) {
            good = list->setObject("blockcount", count);
            count->release();
        }
        vnode_put(file);                /* it stays open; each use gets it for itself */
    }
    vfs_context_rele(context);
    return good;
}

bool IOHDIXHDDriveInKernel::init(OSDictionary *list)
{
    return openFile(list) && (data = (UInt8 *)IOMalloc(MOST)) && IOHDIXHDDrive::init(list);
}

void IOHDIXHDDriveInKernel::free(void)
{
    if (file) {
        vfs_context_t context = vfs_context_create(0);

        if (!vnode_getwithref(file))
            vnode_close(file, mode, context);
        if (context)
            vfs_context_rele(context);
        kauth_cred_unref(&user);
    }
    if (data)
        IOFree(data, MOST);
    IOHDIXHDDrive::free();
}

bool IOHDIXHDDriveInKernel::start(IOService *provider)
{
    thread_t thread;

    if (!IOHDIXHDDrive::start(provider))
        return false;
    retain();                           /* for the thread */
    if (kernel_thread_start(work, this, &thread)) {
        release();
        return false;
    }
    thread_deallocate(thread);
    if (!activate())
        return true;
    end();
    return false;
}

IOReturn IOHDIXHDDriveInKernel::serve(HDIXRequest *request)
{
    int error = 0, left = 0;

    if (request->command == IDLE)
        return kIOReturnSuccess;
    if (vnode_getwithref(file))
        return kIOReturnNoMedia;
    if (request->command == FLUSH) {
        vfs_context_t context = vfs_context_create(0);

        error = context ? VNOP_FSYNC(file, MNT_WAIT, context) : ENOMEM;
        if (context)
            vfs_context_rele(context);
    }
    while (request->blocks && !error) {
        UInt64 count = min(request->blocks, (UInt64)MOST / BLOCK), bytes = count * BLOCK;
        bool write = request->command == WRITE;

        if (write && request->memory->readBytes(request->done, data, bytes) != bytes)
            error = EFAULT;
        else
            error = vn_rdwr(write ? UIO_WRITE : UIO_READ, file, (caddr_t)data, (int)bytes, request->block * BLOCK, UIO_SYSSPACE,
                            IO_NOAUTH, user, &left, 0);
        if (!error && (left || (!write && request->memory->writeBytes(request->done, data, bytes) != bytes)))
            error = EIO;
        if (!error) {
            request->done += bytes;
            request->block += count;
            request->blocks -= count;
        }
    }
    vnode_put(file);
    return !error ? kIOReturnSuccess : error == ENOSPC ? kIOReturnNoSpace : kIOReturnIOError;
}

void IOHDIXHDDriveInKernel::work(void *itself, wait_result_t)
{
    IOHDIXHDDriveInKernel *drive = (IOHDIXHDDriveInKernel *)itself;
    IOReturn why;

    while (HDIXRequest *request = drive->take(&why, THREAD_UNINT))
        drive->finish(request, drive->serve(request));
    drive->release();
    thread_terminate(current_thread());
}

/* ---------------------------------------------------------------- the disk */

OSDefineMetaClassAndStructors(IODiskImageBlockStorageDevice, IOBlockStorageDevice)

bool IODiskImageBlockStorageDevice::attach(IOService *provider)
{
    OSDictionary *protocol = OSDictionary::withCapacity(4), *device = OSDictionary::withCapacity(3);
    const OSSymbol *kind = OSSymbol::withCString(kIOPropertyPhysicalInterconnectTypeVirtual);
    const OSSymbol *name = OSSymbol::withCString("Disk Image"), *revision = OSSymbol::withCString("10.5v199");
    const OSSymbol *vendor = OSSymbol::withCString("Apple");
    IOHDIXHDDrive *its = OSDynamicCast(IOHDIXHDDrive, provider);
    bool good = its && protocol && device && kind && name && revision && vendor && IOBlockStorageDevice::attach(provider);

    if (good) {
        OSString *where = OSDynamicCast(OSString, its->getProperty(kIOPropertyPhysicalInterconnectLocationKey));
        OSString *type = OSDynamicCast(OSString, its->getProperty("image-type"));
        OSObject *value;

        drive = its;
        drive->retain();
        strlcpy(product, type ? type->getCStringNoCopy() : "disk image", sizeof(product));

        protocol->setObject(kIOPropertyPhysicalInterconnectTypeKey, kind);
        if (where) {
            protocol->setObject(kIOPropertyPhysicalInterconnectLocationKey, where);
            if ((where->isEqualTo("File") || where->isEqualTo("Network")) && (value = its->getProperty("image-path")))
                protocol->setObject("Virtual Interface Location Path", value);
        }
        if ((value = its->getProperty("system-image")))
            protocol->setObject("Virtual Interface System Image", value);
        setProperty(kIOPropertyProtocolCharacteristicsKey, protocol);

        device->setObject(kIOPropertyProductNameKey, name);
        device->setObject(kIOPropertyProductRevisionLevelKey, revision);
        device->setObject(kIOPropertyVendorNameKey, vendor);
        setProperty(kIOPropertyDeviceCharacteristicsKey, device);

        setProperty("autodiskmount", its->getProperty("autodiskmount"));
        setProperty(kIOMaximumBlockCountReadKey, MOST / BLOCK, 64);
        setProperty(kIOMaximumBlockCountWriteKey, MOST / BLOCK, 64);
    }
    OSSafeRelease(vendor);
    OSSafeRelease(revision);
    OSSafeRelease(name);
    OSSafeRelease(kind);
    OSSafeRelease(device);
    OSSafeRelease(protocol);
    return good;
}

void IODiskImageBlockStorageDevice::free(void)
{
    OSSafeRelease(drive);
    IOBlockStorageDevice::free();
}

IOReturn IODiskImageBlockStorageDevice::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks, IOStorageAttributes *,
                                                         IOStorageCompletion *completion)
{
    bool write = buffer->getDirection() == kIODirectionOut;

    if (!nblks || block >= drive->blocks || nblks > drive->blocks - block || buffer->getLength() < nblks * BLOCK)
        return kIOReturnBadArgument;
    if (write && drive->readOnly)
        return kIOReturnNotWritable;
    return drive->add(write ? WRITE : READ, buffer, block, nblks, completion);
}

UInt32 IODiskImageBlockStorageDevice::doGetFormatCapacities(UInt64 *capacities, UInt32 capacitiesMaxCount) const
{
    if (capacities && capacitiesMaxCount)
        capacities[0] = drive->blocks * BLOCK;
    return 1;
}
