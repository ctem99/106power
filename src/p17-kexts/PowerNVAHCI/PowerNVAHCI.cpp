/*
 * PowerNVAHCI: a SATA controller of the AHCI kind and its disks, for the 64-bit PowerPC kernel. Apple's AppleAHCIPort and IOAHCIFamily
 * are closed and exist for ppc and i386 alone. The order of the steps that bring up controller and port follows OpenBSD's ahci(4),
 * sys/dev/ic/ahci.c of OpenBSD 6.9, and ahcireg.h, the registers' names and values, is its header (its licence is there).
 *
 * How a request goes. Any thread hands one in (doAsyncReadWrite). It joins the disk's queue and, while a slot of the controller's 32 is
 * free, goes on to the controller from that same thread, so many processors start requests at once and up to 32 are with the disk
 * (native command queuing). The data's addresses are the memory's own, of 64 bits: IODMACommand asks the bridge's mapper to be left
 * out. When some are done, the interrupt says so to the disk's own work loop, which takes all that are ended, refills the slots and
 * then answers.
 *
 * Without queuing, one runs at a time. An order to empty the disk's cache runs alone as well, after all before it and before all after
 * it. When a request fails, the disk gives up all it has: the port is reset and each of them is run once more by itself, so that only
 * the one the disk cannot do gets an error. A request that is not answered in TICKS ticks of the timer is treated as a failed one.
 *
 * A drive for discs takes SCSI commands in packets. It gets a class of its own, org_106power_PowerNVAHCIPacket, which moves one such
 * command at a time and knows nothing of what it means; that is the SCSI family's, which reaches it through the driver PowerNVATAPI.
 *
 * Not here: port multipliers, disks that come or go while the system runs, disks without 48-bit addresses, sleep.
 */
#include "PowerNVAHCI.h"

#define __packed __attribute__ ((packed))
#define __aligned(n) __attribute__ ((aligned(n)))
#include "ahcireg.h"

#include <IOKit/IOBSD.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>

#define NAME "PowerNVAHCI: "

/* the ones in a word; the compiler's own way calls a function the kernel has not */
static int bits(UInt32 word)
{
    int n = 0;

    for (; word; word &= word - 1)
        n++;
    return n;
}

/* where things are in the memory that is shared with the controller */
enum {
    LIST = 0, RECEIVED = 0x400, IDENTITY = 0x800, TABLES = 0x1000,
    TABLE = 0x2000,                     /* bytes for a slot's command table: the command, and a list of pieces of memory */
    TABLE_LIST = 0x80,
    PIECES = (TABLE - TABLE_LIST) / 16,
    SHARED = TABLES + SLOTS * TABLE
};
enum {
    MAX_BYTES = 1984 * 1024,            /* in one request: 497 pages at most, so its pieces always fit */
    PACKET = 0x40,                      /* in a command table: the packet's command */
    SMALL = TABLES + TABLE, SMALL_BYTES = 4096, /* the data of a packet's short answer, for a port with one command table */
    PACKET_SHARED = SMALL + SMALL_BYTES,
    MAX_PIECE = 4 * 1024 * 1024,        /* the 22 bits of a piece's length */
    PERIOD = 5000, TICKS = 7            /* 30 s at least */
};
/* the ATA commands and what IDENTIFY DEVICE says, ATA/ATAPI-8 ACS */
enum {
    READ_DMA_EXT = 0x25, WRITE_DMA_EXT = 0x35, WRITE_DMA_FUA_EXT = 0x3d, READ_FPDMA_QUEUED = 0x60, WRITE_FPDMA_QUEUED = 0x61,
    FLUSH_CACHE_EXT = 0xea, IDENTIFY_DEVICE = 0xec, PACKET_COMMAND = 0xa0, IDENTIFY_PACKET_DEVICE = 0xa1
};
#define STOPPED (AHCI_PREG_IS_TFES | AHCI_PREG_IS_HBFS | AHCI_PREG_IS_HBDS | AHCI_PREG_IS_IFS)
#define WANTED (STOPPED | AHCI_PREG_IS_SDBS | AHCI_PREG_IS_DHRS | AHCI_PREG_IS_PSS)
#define SIGNATURE_DISK 0x00000101
#define SIGNATURE_PACKET 0xeb140101

/* the memory's order: what was written to memory before it is there before a register is, what a register said before memory is read */
static inline void barrier(void)
{
    __asm__ volatile ("sync" : : : "memory");
}

#define super IOService
OSDefineMetaClassAndStructors(org_106power_PowerNVAHCI, IOService)

bool org_106power_PowerNVAHCI::reset(UInt32 *there)
{
    UInt32 keep;
    int i;

    /* what the firmware wrote there and the reset may lose */
    keep = (OSReadLittleInt32(registers, AHCI_REG_CAP) & AHCI_REG_CAP_SMPS) | AHCI_REG_CAP_SSS;
    *there = OSReadLittleInt32(registers, AHCI_REG_PI);
    OSWriteLittleInt32(registers, AHCI_REG_GHC, AHCI_REG_GHC_AE);
    OSSynchronizeIO();
    OSWriteLittleInt32(registers, AHCI_REG_GHC, AHCI_REG_GHC_AE | AHCI_REG_GHC_HR);
    OSSynchronizeIO();
    for (i = 0; OSReadLittleInt32(registers, AHCI_REG_GHC) & AHCI_REG_GHC_HR; i++) {
        if (i == 1000)
            return false;
        IOSleep(1);
    }
    OSWriteLittleInt32(registers, AHCI_REG_GHC, AHCI_REG_GHC_AE);
    OSSynchronizeIO();
    OSWriteLittleInt32(registers, AHCI_REG_CAP, keep);
    OSWriteLittleInt32(registers, AHCI_REG_PI, *there);
    OSSynchronizeIO();
    can = OSReadLittleInt32(registers, AHCI_REG_CAP);
    return *there != 0 && can != 0xffffffff;
}

/* for the memory of a request; whole: for memory that has to be one piece for the controller, which the bridge's table makes of it */
IODMACommand *org_106power_PowerNVAHCI::command(bool whole)
{
    if (whole)
        return IODMACommand::withSpecification(kIODMACommandOutputHost64, 32, 0, IODMACommand::kMapped, 0, 1, mapper);
    if (can & AHCI_REG_CAP_S64A)
        return IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, MAX_PIECE, IODMACommand::kBypassed, 0, 2, mapper);
    return IODMACommand::withSpecification(kIODMACommandOutputHost64, 32, MAX_PIECE, IODMACommand::kMapped, 0, 2, mapper);
}

/* in the interrupt itself. The line may be another device's too. What the ports have to say is taken from them here, which ends the
 * request for this interrupt; the rest is for each disk's own work loop, so there is none for the controller's */
bool org_106power_PowerNVAHCI::interrupt(OSObject *owner, IOFilterInterruptEventSource *)
{
    org_106power_PowerNVAHCI *self = (org_106power_PowerNVAHCI *)owner;
    UInt32 ports = OSReadLittleInt32(self->registers, AHCI_REG_IS), left = ports;
    int port;

    if (!ports || ports == 0xffffffff)
        return false;
    for (; left; left &= left - 1) {
        port = __builtin_ctz(left);
        if (self->disks[port])
            self->disks[port]->interrupt();
        else if (self->packets[port])
            self->packets[port]->interrupt();
    }
    OSWriteLittleInt32(self->registers, AHCI_REG_IS, ports);
    OSSynchronizeIO();
    return false;
}

bool org_106power_PowerNVAHCI::start(IOService *provider)
{
    UInt32 there, left;
    int port, found = 0, drives = 0;

    if (!super::start(provider) || !(card = OSDynamicCast(IOPCIDevice, provider)))
        return false;
    card->retain();
    card->setMemoryEnable(true);
    card->setBusMasterEnable(true);
    mapper = IOMapper::copyMapperForDevice(card);
    if (!mapper || !(map = card->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5))) {
        IOLog(NAME "%s: no %s\n", card->getName(), mapper ? "registers" : "mapper");
        return false;
    }
    registers = (volatile UInt8 *)map->getVirtualAddress();
    if (!reset(&there)) {
        IOLog(NAME "%s: the controller does not come out of its reset\n", card->getName());
        return false;
    }
    workLoop = IOWorkLoop::workLoop();
    source = IOFilterInterruptEventSource::filterInterruptEventSource(this, nothing, interrupt, card, 0);
    if (!workLoop || !source || workLoop->addEventSource(source) != kIOReturnSuccess) {
        IOLog(NAME "%s: no interrupt\n", card->getName());
        return false;
    }
    for (left = there; left; left &= left - 1) {
        port = __builtin_ctz(left);
        disks[port] = org_106power_PowerNVAHCIDisk::atPort(this, port);
        found += disks[port] != 0;
        if (!disks[port])
            packets[port] = org_106power_PowerNVAHCIPacket::atPort(this, port);
        drives += packets[port] != 0;
    }
    OSWriteLittleInt32(registers, AHCI_REG_IS, 0xffffffff);
    OSWriteLittleInt32(registers, AHCI_REG_GHC, AHCI_REG_GHC_AE | AHCI_REG_GHC_IE);
    OSSynchronizeIO();
    source->enable();
    IOLog(NAME "%s: %d of %d ports with a disk, %d commands%s, addresses of %d bits\n", card->getName(), found, bits(there),
          (int)AHCI_REG_CAP_NCS(can), can & AHCI_REG_CAP_SNCQ ? " queued" : "", can & AHCI_REG_CAP_S64A ? 64 : 32);
    if (drives)
        IOLog(NAME "%s: %d ports with a drive for packets\n", card->getName(), drives);
    for (port = 0; port < PORTS; port++) {
        if (disks[port])
            disks[port]->registerService();
        if (packets[port])
            packets[port]->registerService();
    }
    registerService();
    return true;
}

void org_106power_PowerNVAHCI::free(void)
{
    if (source) {
        source->disable();
        if (workLoop)
            workLoop->removeEventSource(source);
        source->release();
    }
    for (int port = 0; port < PORTS; port++) {
        if (disks[port])
            disks[port]->release();
        if (packets[port])
            packets[port]->release();
    }
    if (workLoop)
        workLoop->release();
    if (mapper)
        mapper->release();
    if (map)
        map->release();
    if (card)
        card->release();
    super::free();
}

bool AHCIPort::until(UInt32 at, UInt32 mask, UInt32 value, UInt32 milliseconds)
{
    UInt32 i;

    for (i = 0; (get(at) & mask) != value; i++) {
        if (i == milliseconds)
            return false;
        IOSleep(1);
    }
    return true;
}

bool AHCIPort::stopPort(void)
{
    set(AHCI_PREG_CMD, get(AHCI_PREG_CMD) & ~(AHCI_PREG_CMD_ICC | AHCI_PREG_CMD_ST));
    return until(AHCI_PREG_CMD, AHCI_PREG_CMD_CR, 0, 500);
}

/* after a reset, when the disk has said what it is */
bool AHCIPort::startPort(void)
{
    set(AHCI_PREG_SERR, 0xffffffff);
    if (!until(AHCI_PREG_TFD, AHCI_PREG_TFD_STS_BSY | AHCI_PREG_TFD_STS_DRQ, 0, 30000))
        return false;
    set(AHCI_PREG_IS, 0xffffffff);
    set(AHCI_PREG_CMD, (get(AHCI_PREG_CMD) & ~AHCI_PREG_CMD_ICC) | AHCI_PREG_CMD_ST);
    return true;
}

/* the link anew, which also ends whatever the disk was doing */
bool AHCIPort::resetPort(void)
{
    stopPort();
    set(AHCI_PREG_SCTL, AHCI_PREG_SCTL_IPM_DISABLED | AHCI_PREG_SCTL_DET_INIT);
    IOSleep(2);
    set(AHCI_PREG_SCTL, AHCI_PREG_SCTL_IPM_DISABLED);
    return until(AHCI_PREG_SSTS, AHCI_PREG_SSTS_DET, AHCI_PREG_SSTS_DET_DEV, 1000) && startPort();
}

/* one command with the port's interrupts off and nothing else running */
bool AHCIPort::runAlone(int slot, UInt32 milliseconds)
{
    UInt32 i;

    set(AHCI_PREG_IS, 0xffffffff);
    barrier();
    set(AHCI_PREG_CI, 1U << slot);
    for (i = 0; get(AHCI_PREG_CI) & 1U << slot; i++) {
        if (i == milliseconds || (get(AHCI_PREG_IS) & STOPPED))
            return false;
        IOSleep(1);
    }
    barrier();
    return !(get(AHCI_PREG_IS) & STOPPED) && !(get(AHCI_PREG_TFD) & AHCI_PREG_TFD_STS_ERR);
}

/* takes the port for its caller: gives it `bytes` of memory and starts it. False: nothing is at the port, or it does not get ready */
bool AHCIPort::connect(org_106power_PowerNVAHCI *itsController, int itsPort, UInt32 bytes)
{
    IODMACommand::Segment64 piece;
    UInt64 done = 0;
    UInt32 count = 1;

    controller = itsController;
    port = itsPort;
    registers = controller->registers + AHCI_PORT_REGION(port);
    set(AHCI_PREG_IE, 0);
    /* the power management of the link is off: it costs time at each request after a pause */
    set(AHCI_PREG_SCTL, AHCI_PREG_SCTL_IPM_DISABLED);
    set(AHCI_PREG_CMD, (get(AHCI_PREG_CMD) & ~AHCI_PREG_CMD_ICC) | AHCI_PREG_CMD_ICC_ACTIVE | AHCI_PREG_CMD_SUD | AHCI_PREG_CMD_POD);
    if (!until(AHCI_PREG_SSTS, AHCI_PREG_SSTS_DET, AHCI_PREG_SSTS_DET_DEV, 100))
        return false;

    /* one piece of real memory: a command table is longer than a page, and QEMU refuses a list of pieces that is not in one */
    shared = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut | kIOMemoryPhysicallyContiguous, bytes, 4096);
    sharedMap = controller->command(true);
    if (!shared || !sharedMap || sharedMap->setMemoryDescriptor(shared) != kIOReturnSuccess ||
        sharedMap->genIOVMSegments(&done, &piece, &count) != kIOReturnSuccess || count != 1 || piece.fLength != bytes) {
        IOLog(NAME "port %d: no memory the controller can use\n", port);
        return false;
    }
    structures = (UInt8 *)shared->getBytesNoCopy();
    structuresBus = piece.fIOVMAddr;
    bzero(structures, bytes);
    set(AHCI_PREG_CLB, (UInt32)(structuresBus + LIST));
    set(AHCI_PREG_CLBU, 0);
    set(AHCI_PREG_FB, (UInt32)(structuresBus + RECEIVED));
    set(AHCI_PREG_FBU, 0);
    barrier();
    set(AHCI_PREG_CMD, (get(AHCI_PREG_CMD) & ~AHCI_PREG_CMD_ICC) | AHCI_PREG_CMD_FRE);
    if (!startPort()) {
        IOLog(NAME "port %d: a device that does not get ready\n", port);
        return false;
    }
    return true;
}

/* the port and the controller's hold of the memory, when nothing runs any more */
void AHCIPort::disconnect(void)
{
    if (registers && shared) {
        set(AHCI_PREG_IE, 0);
        stopPort();
        set(AHCI_PREG_CMD, get(AHCI_PREG_CMD) & ~(AHCI_PREG_CMD_ICC | AHCI_PREG_CMD_FRE));
        until(AHCI_PREG_CMD, AHCI_PREG_CMD_FR, 0, 500);
    }
    if (sharedMap) {
        sharedMap->clearMemoryDescriptor();
        sharedMap->release();
        sharedMap = 0;
    }
    if (shared) {
        shared->release();
        shared = 0;
    }
}

/* the 512 bytes in which the device says what it is, to IDENTITY */
bool AHCIPort::ask(UInt8 question)
{
    UInt8 *fis = structures + TABLES;

    fis[0] = 0x27;
    fis[1] = 0x80;
    fis[2] = question;
    OSWriteLittleInt64(fis, TABLE_LIST, structuresBus + IDENTITY);
    OSWriteLittleInt32(fis, TABLE_LIST + 12, 512 - 1);
    OSWriteLittleInt32(structures, LIST, 1 << 16 | 5);
    OSWriteLittleInt32(structures, LIST + 4, 0);
    OSWriteLittleInt64(structures, LIST + 8, structuresBus + TABLES);
    if (runAlone(0, 30000))
        return true;
    IOLog(NAME "port %d: the device does not say what it is, status 0x%x\n", port, (unsigned int)get(AHCI_PREG_TFD));
    return false;
}

#undef super
#define super IOBlockStorageDevice
OSDefineMetaClassAndStructors(org_106power_PowerNVAHCIDisk, IOBlockStorageDevice)

/* the port's disk, or none: then the port is left stopped */
org_106power_PowerNVAHCIDisk *org_106power_PowerNVAHCIDisk::atPort(org_106power_PowerNVAHCI *controller, int port)
{
    org_106power_PowerNVAHCIDisk *disk = new org_106power_PowerNVAHCIDisk;

    if (disk && disk->init(0) && disk->prepare(controller, port) && disk->attach(controller)) {
        if (disk->start(controller))
            return disk;
        disk->detach(controller);
    }
    if (disk)
        disk->release();
    return 0;
}

bool org_106power_PowerNVAHCIDisk::prepare(org_106power_PowerNVAHCI *itsController, int itsPort)
{
    int slot;

    last = &first;
    repairing = true;                   /* until interrupts are on */
    if (!(lock = IOSimpleLockAlloc()) || !connect(itsController, itsPort, SHARED))
        return false;
    for (slot = 0; slot < SLOTS; slot++)
        if (!(commands[slot] = controller->command(false)))
            return false;
    if (get(AHCI_PREG_SIG) != SIGNATURE_DISK) {
        if (get(AHCI_PREG_SIG) != SIGNATURE_PACKET)
            IOLog(NAME "port %d: no disk but a device of signature 0x%08x, left alone\n", port, (unsigned int)get(AHCI_PREG_SIG));
        stopPort();
        return false;
    }
    if (!identify()) {
        stopPort();
        return false;
    }

    workLoop = IOWorkLoop::workLoop();
    source = IOInterruptEventSource::interruptEventSource(this, work);
    timer = IOTimerEventSource::timerEventSource(this, tick);
    if (!workLoop || !source || !timer || workLoop->addEventSource(source) != kIOReturnSuccess ||
        workLoop->addEventSource(timer) != kIOReturnSuccess) {
        stopPort();
        return false;
    }
    source->enable();
    describe();
    set(AHCI_PREG_IS, 0xffffffff);
    repairing = false;
    set(AHCI_PREG_IE, WANTED);
    return true;
}

/* a text of IDENTIFY DEVICE: two characters a word, the first one high, filled up with blanks */
static void text(char *to, const UInt8 *identity, int word, int words)
{
    int i, length = 0;

    for (i = 0; i < words * 2; i++)
        if ((to[i] = identity[(word * 2 + i) ^ 1]) != ' ')
            length = i + 1;
    to[length] = 0;
    for (i = 0; to[i] == ' '; i++)
        ;
    memmove(to, to + i, length + 1 - i);
}

bool org_106power_PowerNVAHCIDisk::identify(void)
{
    const UInt8 *is = structures + IDENTITY;
    UInt32 depth;

    if (!ask(IDENTIFY_DEVICE))
        return false;
#define WORD(n) OSReadLittleInt16(is, 2 * (n))
    if (!(WORD(83) & 1 << 10)) {
        IOLog(NAME "port %d: a disk without 48-bit addresses, left alone\n", port);
        return false;
    }
    blocks = OSReadLittleInt64(is, 200);
    blockSize = 512;
    if ((WORD(106) & 0xd000) == 0x5000)
        blockSize = 2 * OSReadLittleInt32(is, 2 * 117);
    if (!blocks || blockSize < 512 || blockSize > 4096 || (blockSize & (blockSize - 1))) {
        IOLog(NAME "port %d: a disk of %lld blocks of %d bytes, left alone\n", port, blocks, (int)blockSize);
        return false;
    }
    queued = (controller->can & AHCI_REG_CAP_SNCQ) && (WORD(76) & 1 << 8);
    through = (WORD(84) & 0xc040) == 0x4040;
    cached = WORD(85) & 1 << 5;
    depth = AHCI_REG_CAP_NCS(controller->can);
    if (!queued)
        depth = 1;
    else if (depth > (WORD(75) & 0x1fU) + 1)
        depth = (WORD(75) & 0x1f) + 1;
    slots = depth == 32 ? 0xffffffff : (1U << depth) - 1;
    text(serial, is, 10, 10);
    text(revision, is, 23, 4);
    text(product, is, 27, 20);
    IOLog(NAME "port %d: %s, %lld blocks of %d bytes, %d requests at once\n", port, product, blocks, (int)blockSize, (int)depth);
    return true;
}

/* for the registry, where the family looks for the limits of a request */
void org_106power_PowerNVAHCIDisk::describe(void)
{
    UInt16 rate = OSReadLittleInt16(structures + IDENTITY, 2 * 217);
    OSDictionary *is = OSDictionary::withCapacity(4), *link = OSDictionary::withCapacity(2);
    struct { OSDictionary *in; const char *key, *value; } texts[] = {
        { is, kIOPropertyProductNameKey, product },
        { is, kIOPropertyProductRevisionLevelKey, revision },
        { is, kIOPropertyProductSerialNumberKey, serial },
        { is, kIOPropertyMediumTypeKey, rate == 1 ? kIOPropertyMediumTypeSolidStateKey : kIOPropertyMediumTypeRotationalKey },
        { link, kIOPropertyPhysicalInterconnectTypeKey, kIOPropertyPhysicalInterconnectTypeSerialATA },
        { link, kIOPropertyPhysicalInterconnectLocationKey, kIOPropertyInternalKey },
    };
    static const struct { const char *key; UInt64 value; int bits; } limits[] = {
        { kIOMaximumByteCountReadKey, MAX_BYTES, 64 }, { kIOMaximumByteCountWriteKey, MAX_BYTES, 64 },
        { kIOMaximumSegmentCountReadKey, PIECES, 64 }, { kIOMaximumSegmentCountWriteKey, PIECES, 64 },
        { kIOMaximumSegmentByteCountReadKey, MAX_PIECE, 64 }, { kIOMaximumSegmentByteCountWriteKey, MAX_PIECE, 64 },
        { kIOMinimumSegmentAlignmentByteCountKey, 2, 64 }, { kIOMaximumSegmentAddressableBitCountKey, 64, 64 },
    };
    unsigned int i;

    for (i = 0; is && link && i < sizeof(texts) / sizeof(texts[0]); i++)
        if (OSString *value = OSString::withCString(texts[i].value)) {
            texts[i].in->setObject(texts[i].key, value);
            value->release();
        }
    for (i = 0; i < sizeof(limits) / sizeof(limits[0]); i++)
        setProperty(limits[i].key, limits[i].value, limits[i].bits);
    setProperty(kIOCommandPoolSizeKey, bits(slots), 64);
    setProperty("Port", port, 32);
    if (is) {
        setProperty(kIOPropertyDeviceCharacteristicsKey, is);
        is->release();
    }
    if (link) {
        setProperty(kIOPropertyProtocolCharacteristicsKey, link);
        link->release();
    }
}

void org_106power_PowerNVAHCIDisk::free(void)
{
    disconnect();
    if (timer) {
        timer->cancelTimeout();
        if (workLoop)
            workLoop->removeEventSource(timer);
        timer->release();
    }
    if (source) {
        if (workLoop)
            workLoop->removeEventSource(source);
        source->release();
    }
    if (workLoop)
        workLoop->release();
    for (int slot = 0; slot < SLOTS; slot++)
        if (commands[slot])
            commands[slot]->release();
    if (lock)
        IOSimpleLockFree(lock);
    super::free();
}

/* a slot's command: the register FIS from the host to the disk, and which way the data goes */
void org_106power_PowerNVAHCIDisk::order(int slot, bool queue)
{
    const AHCIRequest *request = requests[slot];
    UInt8 *fis = structures + TABLES + slot * TABLE;
    bool write = request->memory && request->memory->getDirection() == kIODirectionOut;
    UInt32 count = (UInt32)request->blocks;
    UInt64 block = request->block;
    int i;

    bzero(fis, 20);
    fis[0] = 0x27;
    fis[1] = 0x80;
    if (!request->memory) {
        fis[2] = FLUSH_CACHE_EXT;
        fis[7] = 0x40;
    } else {
        for (i = 0; i < 3; i++) {
            fis[4 + i] = (UInt8)(block >> 8 * i);
            fis[8 + i] = (UInt8)(block >> (24 + 8 * i));
        }
        fis[7] = 0x40;
        if (queue) {
            fis[2] = write ? WRITE_FPDMA_QUEUED : READ_FPDMA_QUEUED;
            fis[3] = (UInt8)count;
            fis[11] = (UInt8)(count >> 8);
            fis[12] = (UInt8)(slot << 3);
            if (write && request->through && through)
                fis[7] |= 0x80;
        } else {
            fis[2] = !write ? READ_DMA_EXT : request->through && through ? WRITE_DMA_FUA_EXT : WRITE_DMA_EXT;
            fis[12] = (UInt8)count;
            fis[13] = (UInt8)(count >> 8);
        }
    }
    /* the count of pieces, which build() has put there, stays */
    OSWriteLittleInt16(structures, LIST + 32 * slot, 5 | (write ? AHCI_CMD_LIST_FLAG_W : 0));
    OSWriteLittleInt32(structures, LIST + 32 * slot + 4, 0);
}

IOReturn org_106power_PowerNVAHCIDisk::build(int slot)
{
    const AHCIRequest *request = requests[slot];
    UInt8 *table = structures + TABLES + slot * TABLE, *header = structures + LIST + 32 * slot;
    IODMACommand::Segment64 pieces[32];
    IODMACommand *command = commands[slot];
    UInt64 done = 0, bytes = request->blocks * blockSize;
    UInt32 count, all = 0, i;
    IOReturn status;

    if (request->memory) {
        status = command->setMemoryDescriptor(request->memory, false);
        if (status != kIOReturnSuccess)
            return status;
        status = command->prepare(0, bytes);
        if (status != kIOReturnSuccess) {
            command->clearMemoryDescriptor(false);
            return status;
        }
        while (done < bytes) {
            count = sizeof(pieces) / sizeof(pieces[0]);
            status = command->genIOVMSegments(&done, pieces, &count);
            if (status == kIOReturnSuccess && (!count || all + count > PIECES))
                status = kIOReturnMessageTooLarge;
            if (status != kIOReturnSuccess) {
                command->complete();
                command->clearMemoryDescriptor(false);
                return status;
            }
            for (i = 0; i < count; i++, all++) {
                OSWriteLittleInt64(table, TABLE_LIST + 16 * all, pieces[i].fIOVMAddr);
                OSWriteLittleInt32(table, TABLE_LIST + 16 * all + 8, 0);
                OSWriteLittleInt32(table, TABLE_LIST + 16 * all + 12, (UInt32)pieces[i].fLength - 1);
            }
        }
    }
    OSWriteLittleInt16(header, 2, (UInt16)all);
    OSWriteLittleInt64(header, 8, structuresBus + TABLES + slot * TABLE);
    order(slot, queued);
    return kIOReturnSuccess;
}

/* with the lock held. `active` is set together with the registers: collect() takes a slot that is in the one and not in the others
 * for ended */
void org_106power_PowerNVAHCIDisk::issue(int slot)
{
    active |= 1U << slot;
    ticks[slot] = 0;
    barrier();
    if (queued && requests[slot]->memory)
        set(AHCI_PREG_SACT, 1U << slot);
    set(AHCI_PREG_CI, 1U << slot);
}

IOReturn org_106power_PowerNVAHCIDisk::add(IOMemoryDescriptor *memory, UInt64 block, UInt64 count, bool toMedium,
                                           IOStorageCompletion *completion)
{
    AHCIRequest *request = IONew(AHCIRequest, 1);

    if (!request)
        return kIOReturnNoMemory;
    request->next = 0;
    request->memory = memory;
    request->block = block;
    request->blocks = count;
    request->through = toMedium;
    request->completion = *completion;
    request->status = kIOReturnSuccess;
    IOSimpleLockLock(lock);
    if (gone) {
        IOSimpleLockUnlock(lock);
        IODelete(request, AHCIRequest, 1);
        return kIOReturnNotResponding;
    }
    *last = request;
    last = &request->next;
    IOSimpleLockUnlock(lock);
    pump();
    return kIOReturnSuccess;
}

/* gives the controller what waits, in its order, while there are slots */
void org_106power_PowerNVAHCIDisk::pump(void)
{
    AHCIRequest *failed = 0;
    IOReturn status;
    bool arm;
    int slot;

    for (;;) {
        IOSimpleLockLock(lock);
        if (!first || repairing || alone || !(slots & ~taken) || (taken && !first->memory)) {
            IOSimpleLockUnlock(lock);
            break;
        }
        slot = __builtin_ctz(slots & ~taken);
        taken |= 1U << slot;
        requests[slot] = first;
        alone = !first->memory;
        if (!(first = first->next))
            last = &first;
        IOSimpleLockUnlock(lock);

        status = build(slot);

        IOSimpleLockLock(lock);
        if (status == kIOReturnSuccess && gone) {
            IOSimpleLockUnlock(lock);
            status = finish(slot, kIOReturnNotResponding);
            IOSimpleLockLock(lock);
        }
        if (status != kIOReturnSuccess)
            failed = unload(slot, status, failed);
        else if (repairing)
            ready |= 1U << slot;
        else
            issue(slot);
        arm = active && !armed;
        armed |= arm;
        IOSimpleLockUnlock(lock);
        if (arm)
            timer->setTimeoutMS(PERIOD);
    }
    answer(failed);
}

/* the memory of a slot's request belongs to the controller no more */
IOReturn org_106power_PowerNVAHCIDisk::finish(int slot, IOReturn status)
{
    if (requests[slot]->memory) {
        IOReturn copied = commands[slot]->complete();
        commands[slot]->clearMemoryDescriptor(false);
        if (status == kIOReturnSuccess)
            status = copied;
    }
    return status;
}

/* with the lock held: the slot is free, its request goes in front of those that wait for their answer */
AHCIRequest *org_106power_PowerNVAHCIDisk::unload(int slot, IOReturn status, AHCIRequest *others)
{
    AHCIRequest *request = requests[slot];

    requests[slot] = 0;
    taken &= ~(1U << slot);
    if (!request->memory)
        alone = false;
    request->status = status;
    request->next = others;
    return request;
}

void org_106power_PowerNVAHCIDisk::answer(AHCIRequest *list)
{
    AHCIRequest *request;

    while ((request = list)) {
        list = request->next;
        IOStorage::complete(&request->completion, request->status,
                            request->status == kIOReturnSuccess ? request->blocks * blockSize : 0);
        IODelete(request, AHCIRequest, 1);
    }
}

/* takes the requests that are ended from the controller */
void org_106power_PowerNVAHCIDisk::collect(void)
{
    AHCIRequest *done = 0;
    UInt32 ended, left;
    IOReturn status;
    int slot;

    IOSimpleLockLock(lock);
    ended = repairing ? 0 : active & ~(get(AHCI_PREG_CI) | get(AHCI_PREG_SACT));
    active &= ~ended;
    IOSimpleLockUnlock(lock);
    if (!ended)
        return;
    barrier();
    for (left = ended; left; left &= left - 1) {
        slot = __builtin_ctz(left);
        status = finish(slot, kIOReturnSuccess);
        IOSimpleLockLock(lock);
        done = unload(slot, status, done);
        IOSimpleLockUnlock(lock);
    }
    pump();
    answer(done);
}

/* the port has stopped at an error, or does not answer */
void org_106power_PowerNVAHCIDisk::repair(void)
{
    AHCIRequest *done = 0, *request;
    UInt32 left;
    IOReturn status;
    bool works;
    int slot;

    IOSimpleLockLock(lock);
    repairing = true;
    left = active;
    active = 0;
    IOSimpleLockUnlock(lock);
    set(AHCI_PREG_IE, 0);
    IOLog(NAME "port %d: status 0x%x, link 0x%x, %d requests are done again\n", port, (unsigned int)get(AHCI_PREG_TFD),
          (unsigned int)get(AHCI_PREG_SERR), bits(left));
    works = resetPort();
    for (; left; left &= left - 1) {
        slot = __builtin_ctz(left);
        request = requests[slot];
        order(slot, false);
        status = !works ? kIOReturnNotResponding : runAlone(slot, 30000) ? kIOReturnSuccess : kIOReturnIOError;
        if (status == kIOReturnIOError) {
            IOLog(NAME "port %d: %s of %lld blocks at %lld fails, status 0x%x\n", port, !request->memory ? "flush" :
                  request->memory->getDirection() == kIODirectionOut ? "write" : "read", request->blocks, request->block,
                  (unsigned int)get(AHCI_PREG_TFD));
            works = resetPort();
        }
        status = finish(slot, status);
        IOSimpleLockLock(lock);
        done = unload(slot, status, done);
        IOSimpleLockUnlock(lock);
    }
    OSBitAndAtomic(0, &errors);
    set(AHCI_PREG_IS, 0xffffffff);
    IOSimpleLockLock(lock);
    if (works) {
        repairing = false;
        for (; ready; ready &= ready - 1)
            issue(__builtin_ctz(ready));
    } else {
        gone = true;
        left = ready;
        ready = 0;
        while ((request = first)) {
            first = request->next;
            request->status = kIOReturnNotResponding;
            request->next = done;
            done = request;
        }
        last = &first;
    }
    IOSimpleLockUnlock(lock);
    if (works) {
        set(AHCI_PREG_IE, WANTED);
        pump();
    } else {
        for (; left; left &= left - 1) {
            slot = __builtin_ctz(left);
            status = finish(slot, kIOReturnNotResponding);
            IOSimpleLockLock(lock);
            done = unload(slot, status, done);
            IOSimpleLockUnlock(lock);
        }
        IOLog(NAME "port %d: the disk is lost\n", port);
    }
    answer(done);
}

/* from the controller's, in the interrupt itself */
void org_106power_PowerNVAHCIDisk::interrupt(void)
{
    UInt32 why = get(AHCI_PREG_IS);

    set(AHCI_PREG_IS, why);
    if (why & STOPPED)
        OSBitOrAtomic(why & STOPPED, &errors);
    source->interruptOccurred(0, 0, 0);
}

void org_106power_PowerNVAHCIDisk::work(OSObject *owner, IOInterruptEventSource *, int)
{
    org_106power_PowerNVAHCIDisk *self = (org_106power_PowerNVAHCIDisk *)owner;
    UInt32 errors = OSBitAndAtomic(0, &self->errors);

    self->collect();
    if (errors && !self->gone)
        self->repair();
}

void org_106power_PowerNVAHCIDisk::tick(OSObject *owner, IOTimerEventSource *timer)
{
    org_106power_PowerNVAHCIDisk *self = (org_106power_PowerNVAHCIDisk *)owner;
    UInt32 left;
    bool late = false, again;

    self->collect();
    IOSimpleLockLock(self->lock);
    for (left = self->active; left; left &= left - 1)
        late |= ++self->ticks[__builtin_ctz(left)] >= TICKS;
    again = self->armed = self->active != 0;
    IOSimpleLockUnlock(self->lock);
    if (again)
        timer->setTimeoutMS(PERIOD);
    if (late)
        self->repair();
}

IOReturn org_106power_PowerNVAHCIDisk::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks,
                                                        IOStorageAttributes *attributes, IOStorageCompletion *completion)
{
    if (!buffer || !nblks || nblks > MAX_BYTES / blockSize || block >= blocks || nblks > blocks - block)
        return kIOReturnBadArgument;
    return add(buffer, block, nblks, attributes && (attributes->options & kIOStorageOptionForceUnitAccess), completion);
}

UInt32 org_106power_PowerNVAHCIDisk::doGetFormatCapacities(UInt64 *capacities, UInt32 capacitiesMaxCount) const
{
    if (capacities && capacitiesMaxCount)
        capacities[0] = blocks * blockSize;
    return 1;
}

/* one thread that waits for its own order */
struct Waiter {
    IOLock *lock;
    bool done;
    IOReturn status;
};

void org_106power_PowerNVAHCIDisk::wake(void *target, void *, IOReturn status, UInt64)
{
    Waiter *waiter = (Waiter *)target;

    IOLockLock(waiter->lock);
    waiter->status = status;
    waiter->done = true;
    IOLockWakeup(waiter->lock, waiter, true);
    IOLockUnlock(waiter->lock);
}

IOReturn org_106power_PowerNVAHCIDisk::doSynchronizeCache(void)
{
    Waiter waiter = { IOLockAlloc(), false, kIOReturnSuccess };
    IOStorageCompletion completion = { &waiter, wake, 0 };
    IOReturn status;

    if (!waiter.lock)
        return kIOReturnNoMemory;
    status = add(0, 0, 0, false, &completion);
    if (status == kIOReturnSuccess) {
        IOLockLock(waiter.lock);
        while (!waiter.done)
            IOLockSleep(waiter.lock, &waiter, THREAD_UNINT);
        IOLockUnlock(waiter.lock);
        status = waiter.status;
    }
    IOLockFree(waiter.lock);
    return status;
}

#undef super
#define super IOService
OSDefineMetaClassAndStructors(org_106power_PowerNVAHCIPacket, IOService)

/* the port's drive, or none; what is at the port has said so after the disk's driver has started it */
org_106power_PowerNVAHCIPacket *org_106power_PowerNVAHCIPacket::atPort(org_106power_PowerNVAHCI *controller, int port)
{
    volatile UInt8 *registers = controller->registers + AHCI_PORT_REGION(port);
    org_106power_PowerNVAHCIPacket *drive;

    if ((OSReadLittleInt32(registers, AHCI_PREG_SSTS) & AHCI_PREG_SSTS_DET) != AHCI_PREG_SSTS_DET_DEV ||
        OSReadLittleInt32(registers, AHCI_PREG_SIG) != SIGNATURE_PACKET)
        return 0;
    drive = new org_106power_PowerNVAHCIPacket;
    if (drive && drive->init(0) && drive->prepare(controller, port) && drive->attach(controller)) {
        if (drive->start(controller))
            return drive;
        drive->detach(controller);
    }
    if (drive)
        drive->release();
    return 0;
}

bool org_106power_PowerNVAHCIPacket::prepare(org_106power_PowerNVAHCI *itsController, int itsPort)
{
    if (!connect(itsController, itsPort, PACKET_SHARED) || !ask(IDENTIFY_PACKET_DEVICE))
        return false;
    packetLength = structures[IDENTITY] & 3 ? 16 : 12;
    mapping = controller->command(false);
    workLoop = IOWorkLoop::workLoop();
    source = IOInterruptEventSource::interruptEventSource(this, work);
    timer = IOTimerEventSource::timerEventSource(this, tick);
    lock = IOSimpleLockAlloc();
    if (!lock || !mapping || !workLoop || !source || !timer || workLoop->addEventSource(source) != kIOReturnSuccess ||
        workLoop->addEventSource(timer) != kIOReturnSuccess)
        return false;
    source->enable();
    describe();
    set(AHCI_PREG_IS, 0xffffffff);
    set(AHCI_PREG_IE, WANTED);
    return true;
}

/* for the registry: the cable, and the limits of a command, which the storage families look for */
void org_106power_PowerNVAHCIPacket::describe(void)
{
    const UInt8 *is = structures + IDENTITY;
    OSDictionary *link = OSDictionary::withCapacity(2);
    static const struct { const char *key; UInt64 value; } limits[] = {
        { kIOMaximumSegmentCountReadKey, PIECES }, { kIOMaximumSegmentCountWriteKey, PIECES },
        { kIOMaximumSegmentByteCountReadKey, MAX_PIECE }, { kIOMaximumSegmentByteCountWriteKey, MAX_PIECE },
        { kIOMinimumSegmentAlignmentByteCountKey, 2 }, { kIOMaximumSegmentAddressableBitCountKey, 64 },
    };
    char product[41], revision[9];
    unsigned int i;

    text(revision, is, 23, 4);
    text(product, is, 27, 20);
    IOLog(NAME "port %d: %s, revision %s, takes packets of %d bytes\n", port, product, revision, (int)packetLength);
    setProperty("Product Name", product);
    setProperty("Port", port, 32);
    for (i = 0; i < sizeof(limits) / sizeof(limits[0]); i++)
        setProperty(limits[i].key, limits[i].value, 64);
    if (link) {
        OSString *type = OSString::withCString(kIOPropertyPhysicalInterconnectTypeSerialATA);
        OSString *place = OSString::withCString(kIOPropertyInternalKey);

        if (type) {
            link->setObject(kIOPropertyPhysicalInterconnectTypeKey, type);
            type->release();
        }
        if (place) {
            link->setObject(kIOPropertyPhysicalInterconnectLocationKey, place);
            place->release();
        }
        setProperty(kIOPropertyProtocolCharacteristicsKey, link);
        link->release();
    }
}

void org_106power_PowerNVAHCIPacket::free(void)
{
    disconnect();
    if (timer) {
        timer->cancelTimeout();
        if (workLoop)
            workLoop->removeEventSource(timer);
        timer->release();
    }
    if (source) {
        if (workLoop)
            workLoop->removeEventSource(source);
        source->release();
    }
    if (workLoop)
        workLoop->release();
    if (mapping)
        mapping->release();
    if (lock)
        IOSimpleLockFree(lock);
    super::free();
}

UInt32 org_106power_PowerNVAHCIPacket::longest(void) const
{
    return MAX_BYTES;
}

/* the command's table and header. Short data go through the shared memory, which takes any address and any length */
bool org_106power_PowerNVAHCIPacket::build(void)
{
    UInt8 *table = structures + TABLES;
    IODMACommand::Segment64 pieces[32];
    UInt64 done = 0;
    UInt32 count, all = 0, i;

    if (command.length > packetLength || (command.count && !command.memory) || command.count > MAX_BYTES)
        return false;
    if (command.count && command.count <= SMALL_BYTES) {
        if (command.write && command.memory->readBytes(command.offset, structures + SMALL, command.count) != command.count)
            return false;
        OSWriteLittleInt64(table, TABLE_LIST, structuresBus + SMALL);
        OSWriteLittleInt32(table, TABLE_LIST + 8, 0);
        OSWriteLittleInt32(table, TABLE_LIST + 12, (UInt32)((command.count + 1) & ~1ULL) - 1);
        all = 1;
    } else if (command.count) {
        if ((command.count & 1) || mapping->setMemoryDescriptor(command.memory, false) != kIOReturnSuccess)
            return false;
        if (mapping->prepare(command.offset, command.count) != kIOReturnSuccess) {
            mapping->clearMemoryDescriptor(false);
            return false;
        }
        mapped = true;
        while (done < command.count) {
            count = sizeof(pieces) / sizeof(pieces[0]);
            if (mapping->genIOVMSegments(&done, pieces, &count) != kIOReturnSuccess || !count || all + count > PIECES)
                return false;
            for (i = 0; i < count; i++, all++) {
                OSWriteLittleInt64(table, TABLE_LIST + 16 * all, pieces[i].fIOVMAddr);
                OSWriteLittleInt32(table, TABLE_LIST + 16 * all + 8, 0);
                OSWriteLittleInt32(table, TABLE_LIST + 16 * all + 12, (UInt32)pieces[i].fLength - 1);
            }
        }
    }
    bzero(table, TABLE_LIST);
    table[0] = 0x27;
    table[1] = 0x80;
    table[2] = PACKET_COMMAND;
    table[3] = 1 | (command.write ? 0 : 1 << 2);        /* the data by DMA, and which way they go */
    table[6] = 0x20;
    memcpy(table + PACKET, command.bytes, sizeof(command.bytes));
    OSWriteLittleInt16(structures, LIST, 5 | AHCI_CMD_LIST_FLAG_A | (command.write ? AHCI_CMD_LIST_FLAG_W : 0));
    OSWriteLittleInt16(structures, LIST + 2, (UInt16)all);
    OSWriteLittleInt32(structures, LIST + 4, 0);
    OSWriteLittleInt64(structures, LIST + 8, structuresBus + TABLES);
    return true;
}

bool org_106power_PowerNVAHCIPacket::send(const Command *next)
{
    if (!OSCompareAndSwap(0, 1, &busy))
        return false;
    command = *next;
    mapped = false;
    if (!gone && build()) {
        OSBitAndAtomic(0, &errors);
        if (command.milliseconds)
            timer->setTimeoutMS(command.milliseconds);
        barrier();
        IOSimpleLockLock(lock);
        issued = true;
        set(AHCI_PREG_CI, 1);
        IOSimpleLockUnlock(lock);
    } else {
        barrier();
        refused = true;
        source->interruptOccurred(0, 0, 0);
    }
    return true;
}

/* on the work loop: gives the answer. The next command may come from inside it */
void org_106power_PowerNVAHCIPacket::finish(Outcome outcome)
{
    Command was = command;
    UInt64 moved = issued ? OSReadLittleInt32(structures, LIST + 4) : 0;

    timer->cancelTimeout();
    if (moved > was.count)
        moved = was.count;
    if (mapped) {
        if (mapping->complete() != kIOReturnSuccess && outcome == FINE)
            outcome = FAILED;
        mapping->clearMemoryDescriptor(false);
        mapped = false;
    } else if (moved && !was.write && was.memory->writeBytes(was.offset, structures + SMALL, moved) != moved)
        outcome = FAILED;
    issued = refused = false;
    barrier();
    OSCompareAndSwap(1, 0, &busy);
    was.answer(was.target, was.parameter, outcome, moved);
}

void org_106power_PowerNVAHCIPacket::work(bool late)
{
    UInt32 why, state;
    Outcome outcome;
    bool runs, ended;

    if (refused) {
        finish(gone ? LOST : FAILED);
        return;
    }
    IOSimpleLockLock(lock);
    runs = issued;
    ended = runs && !(get(AHCI_PREG_CI) & 1);
    IOSimpleLockUnlock(lock);
    why = errors;
    if (!runs || (!ended && !why && !late))
        return;
    barrier();
    if (ended && !why) {
        finish(FINE);
        return;
    }
    state = get(AHCI_PREG_TFD);
    if (why == AHCI_PREG_IS_TFES && (state & AHCI_PREG_TFD_STS_ERR) && !(state & (AHCI_PREG_TFD_STS_BSY | AHCI_PREG_TFD_STS_DRQ))) {
        /* an answer of the drive, not a fault: the port goes on, and the drive keeps its sense data */
        outcome = CHECK;
        gone = !(stopPort() && startPort()) && !resetPort();
    } else {
        IOLog(NAME "port %d: packet 0x%02x %s, status 0x%x, link 0x%x\n", port, command.bytes[0], why ? "fails" : "is not answered",
              (unsigned int)state, (unsigned int)get(AHCI_PREG_SERR));
        outcome = why ? FAILED : LATE;
        gone = !resetPort();
    }
    OSBitAndAtomic(0, &errors);
    if (gone)
        IOLog(NAME "port %d: the drive is lost\n", port);
    finish(gone ? LOST : outcome);
}

void org_106power_PowerNVAHCIPacket::interrupt(void)
{
    UInt32 why = get(AHCI_PREG_IS);

    set(AHCI_PREG_IS, why);
    if (why & STOPPED)
        OSBitOrAtomic(why & STOPPED, &errors);
    source->interruptOccurred(0, 0, 0);
}

void org_106power_PowerNVAHCIPacket::work(OSObject *owner, IOInterruptEventSource *, int)
{
    ((org_106power_PowerNVAHCIPacket *)owner)->work(false);
}

void org_106power_PowerNVAHCIPacket::tick(OSObject *owner, IOTimerEventSource *)
{
    ((org_106power_PowerNVAHCIPacket *)owner)->work(true);
}
