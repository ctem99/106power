/*
 * PowerNVIPR: IBM's SAS RAID adapter 1014:034a (57D7 and others of its kind, which IBM calls SIS-64) and its volumes, for the 64-bit
 * PowerPC kernel. What the adapter expects is read from Linux's driver, drivers/scsi/ipr.c (C) and ipr.h (H) of commit
 * ca20d5a011d35fc25e328fe31ac47f7aae557c5a; no code is taken over. iprreg.h has the numbers, each with its line there.
 *
 * What may be written to. A volume is read-only, for programs and for the kernel, unless the boot-arg
 *     ipr_write=0:2:<n>@<device id>[,...]      a volume named without its device id is not written to
 * names it, by the name Linux gives it: host 0, bus 2, target n, in the order of the adapter's table (C 7036-7062, 1151-1155). <device id>
 * is the adapter's own number for the volume, in hexadecimal, as the log and Linux's attribute device_id show it; with it the volume is
 * only written to when it is that one. A list with an error in it names nothing, nor does one where only some have a device id: the
 * firmware's prompt cuts a long line off (80 characters), and the last name must not pass without its id. Never written to, even when
 * named, are the volumes in never[] and any that begins as a disk of AIX does. The numbers move when a volume is missing: a disk of AIX
 * that is not in never[] shows that they have, and then only volumes named with their device id are written to.
 * This is decided three times: the volume says that it is write-protected, so that nothing opens it for writing; add() refuses a write;
 * and send(), the only function that gives a command to the adapter, reads the finished request block once more. It lets nothing pass that
 * is not in the table orders[], and the commands there that write only for a volume that may be written to, within its blocks. No
 * command that makes, deletes, formats, starts, changes or repairs an array, sets the block size of a disk, or loads firmware is in the
 * table; nor is MODE SELECT, which Linux's driver sends the adapter at each start (C 6782-6946) for a parallel SCSI bus and for a second
 * adapter, nor the switch of the volumes' write cache (C 7163-7186): the adapter's settings stay as they are.
 *
 * What a volume gets that is only read: TEST UNIT READY, READ CAPACITY, MODE SENSE and READ. After a reset of the adapter a volume can
 * answer that it wants START UNIT before it is read (H 113); it gets that then, but for those in never[], which stay unread until the
 * next system starts them. No volume that is only read gets SYNCHRONIZE CACHE.
 *
 * The volumes are IOBlockStorageDevices, not targets of the SCSI family: that family lets programs send commands of their own
 * (SCSITaskUserClient), and the volumes know no command that IOStorageFamily does not ask for.
 *
 * How a request goes. Any thread hands one in (doAsyncReadWrite). It joins the volume's queue and, while one of the volume's 64 slots is
 * free, goes on to the adapter from that same thread; so many processors start requests at once, on 15 volumes 960 of them, within the
 * 1000 the adapter takes (C 143); for one volume IBM's tools allow 128 and more (iprutils 2d546786d0c1, iprlib.c 9644-9655). The adapter
 * writes the number of a request that is done into one answer queue in memory and interrupts, by message where that works, else by the
 * line. The driver's work loop takes the answers. One queue is enough here: the volumes are disks, and all of them together make some
 * thousand answers a second.
 *
 * What a flush means. The 57D7 has no write cache of its own (IBM, Managing PCIe adapters, p8hcd.pdf PDF p. 252, and p. 247: a volatile one
 * for Linux alone, which Linux's driver switches on, commit 1a47af26b71e). While it is off a volume has no caching page and refuses
 * SYNCHRONIZE CACHE, both with 05240000; Linux's sd then takes the volume as "write through" and sends no flush (sd_read_cache_type()).
 * A volume that refuses both has nothing to flush: a write is on the disk when it is answered, and a flush succeeds without a command. In
 * every other case the command is sent, and its failure is the flush's. A cache that another system has switched on goes off with a
 * reset of the adapter and may lose what it held: the next flush fails then.
 *
 * Errors. A request that ends with a passing cause is sent again, up to TRIES times. When the adapter stops, says so, or does not answer
 * a request within VOLUME_TIME, it is reset and started anew, up to four times; what it had is then sent once more, and a request that
 * was with it at two such resets fails. After the reset each volume is found again by its identity, never by its number or handle.
 *
 * Before the machine goes off or restarts, the adapter gets IOA SHUTDOWN, with which it writes its cache to the disks (C 8386-8412), and up
 * to ten minutes for it: the kernel's own limit of 30 s is held off by hold().
 *
 * Not here: volumes that come while the system runs (they are there after the next start), a second adapter for the same disks, disks
 * that are in no array, sleep, the adapter's dump.
 */
#include "PowerNVIPR.h"

#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>

extern "C" {
extern int (*PE_halt_restart)(unsigned int type);
boolean_t ml_at_interrupt_context(void);
boolean_t ml_get_interrupts_enabled(void);
}

#define NAME "PowerNVIPR: "

enum {
    BLOCK = 0x800,                      /* bytes for a request block with its list and its status */
    LIST = BLOCK_BYTES_ALL,
    PIECES = 64,                        /* in the list (H 171) */
    STATUS = LIST + PIECES * PIECE_ALL,
    MAX_BYTES = 512 * 512,              /* in one request (H 173) */

    /* the shared memory */
    QUEUE_AT = 0, MESSAGES_AT = 0x1000, MESSAGE_ROOM = 0x1000, BLOCKS_AT = MESSAGES_AT + MESSAGES * MESSAGE_ROOM, DATA_AT = 0x8000,
    DATA_BYTES = 0x21000, SHARED = DATA_AT + DATA_BYTES,

    TRIES = 5, NOT_READY_TRIES = 60,    /* one each second */
    PATIENCE_SECONDS = 5,               /* for the partitions of a volume, before the next is offered */
    PERIOD = 1000, DEAF_PERIOD = 2      /* of the timer, in milliseconds */
};

/* the volumes that are never written to, whatever ipr_write says: other systems are on them. 0, 1 and 4 have AIX's label, 7 a
 * program of AIX at its start */
static const UInt32 never[] = { 0, 1, 2, 4, 7 };

/* Every command the driver can send. What a row says is compared with the request block itself in send(); a command that fits no row is
 * not sent. `at`, `mask`, `value`: a further byte of the command that is to have this value */
enum { NONE, IN, OUT };                 /* the data */
enum { ALL, NOT_NEVER, WRITABLE };      /* which volumes: all, those not in never[], those that may be written to */
static const struct Order {
    const char *name;
    UInt8 opcode, at, mask, value;
    UInt8 kind;
    bool toVolume;                      /* else to the adapter itself */
    UInt8 data;
    UInt8 who;
} orders[] = {
    { "SET ANSWER QUEUE",       SET_ANSWER_QUEUE,    1, 0xff, 0x01,             KIND_ADAPTER, false, NONE, ALL },
    { "INQUIRY",                INQUIRY,             0, 0,    0,                KIND_SCSI,    false, IN,   ALL },
    { "QUERY CONFIGURATION",    QUERY_CONFIGURATION, 0, 0,    0,                KIND_ADAPTER, false, IN,   ALL },
    { "SET SUPPORTED DEVICES",  SET_SUPPORTED,       1, 0xff, SUPPORT_ALL,      KIND_ADAPTER, false, OUT,  ALL },
    { "TAKE MESSAGE (change)",  TAKE_MESSAGE,        1, 0xff, MESSAGE_CHANGE,   KIND_MESSAGE, false, IN,   ALL },
    { "TAKE MESSAGE (log)",     TAKE_MESSAGE,        1, 0xff, MESSAGE_LOG,      KIND_MESSAGE, false, IN,   ALL },
    { "SHUTDOWN",               SHUT_DOWN,           1, 0xff, SHUT_DOWN_WHOLLY, KIND_ADAPTER, false, NONE, ALL },
    { "SHUTDOWN (short)",       SHUT_DOWN,           1, 0xff, SHUT_DOWN_SHORT,  KIND_ADAPTER, false, NONE, ALL },
    { "TEST UNIT READY",        TEST_UNIT_READY,     0, 0,    0,                KIND_SCSI,    true,  NONE, ALL },
    { "START UNIT",             START_STOP_UNIT,     4, 0xff, 0x01,             KIND_SCSI,    true,  NONE, NOT_NEVER },
    { "READ CAPACITY(16)",      SERVICE_ACTION_IN,   1, 0x1f, READ_CAPACITY_16, KIND_SCSI,    true,  IN,   ALL },
    { "MODE SENSE(6)",          MODE_SENSE,          2, 0xff, CACHING_PAGE,     KIND_SCSI,    true,  IN,   ALL },
    { "READ(10)",               READ_10,             0, 0,    0,                KIND_SCSI,    true,  IN,   ALL },
    { "READ(16)",               READ_16,             0, 0,    0,                KIND_SCSI,    true,  IN,   ALL },
    { "WRITE(10)",              WRITE_10,            0, 0,    0,                KIND_SCSI,    true,  OUT,  WRITABLE },
    { "WRITE(16)",              WRITE_16,            0, 0,    0,                KIND_SCSI,    true,  OUT,  WRITABLE },
    { "SYNCHRONIZE CACHE(10)",  SYNCHRONIZE_CACHE,   0, 0,    0,                KIND_SCSI,    true,  NONE, WRITABLE },
};

/* ---- numbers, times, memory ------------------------------------------------------------------------------------------------ */

static inline UInt32 get32(const UInt8 *from) { return *(const volatile UInt32 *)from; }
static inline void put32(UInt8 *to, UInt32 value) { *(volatile UInt32 *)to = value; }
static inline void put64(UInt8 *to, UInt64 value) { *(volatile UInt64 *)to = value; }

/* big-endian, at any address */
static UInt64 number(const UInt8 *from, int bytes)
{
    UInt64 value = 0;

    while (bytes--)
        value = value << 8 | *from++;
    return value;
}

static void write(UInt8 *to, int bytes, UInt64 value)
{
    for (; bytes--; value >>= 8)
        to[bytes] = (UInt8)value;
}

static UInt64 milliseconds(void)
{
    uint64_t now, nanoseconds;

    clock_get_uptime(&now);
    absolutetime_to_nanoseconds(now, &nanoseconds);
    return nanoseconds / 1000000;
}

static int bits(UInt64 word)
{
    int n = 0;

    for (; word; word &= word - 1)
        n++;
    return n;
}

bool IPRMemory::make(IOMapper *mapper, UInt32 size)
{
    IODMACommand::Segment64 piece;
    UInt64 done = 0;
    UInt32 count = 1;

    memory = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut, size, 4096);
    map = IODMACommand::withSpecification(kIODMACommandOutputHost64, 32, 0, IODMACommand::kMapped, 0, 1, mapper);
    if (!memory || !map || map->setMemoryDescriptor(memory) != kIOReturnSuccess ||
        map->genIOVMSegments(&done, &piece, &count) != kIOReturnSuccess || count != 1 || piece.fLength != size)
        return false;
    bytes = (UInt8 *)memory->getBytesNoCopy();
    bus = piece.fIOVMAddr;
    bzero(bytes, size);
    return true;
}

void IPRMemory::drop(void)
{
    if (map) {
        map->clearMemoryDescriptor();
        map->release();
        map = 0;
    }
    if (memory) {
        memory->release();
        memory = 0;
    }
}

/* ---- request blocks -------------------------------------------------------------------------------------------------------- */

/* what stays the same in a block (C 8928-8955) */
static void found(UInt8 *block, UInt64 bus, UInt32 index)
{
    put64(block + BLOCK_ADDRESS, bus);
    put32(block + BLOCK_ANSWER, index << ANSWER_SHIFT);
    *(UInt16 *)(block + BLOCK_STATUS_LENGTH) = STATUS_LENGTH;
    put64(block + BLOCK_STATUS_ADDRESS, bus + STATUS);
    put64(block + BLOCK_LIST_ADDRESS, bus + LIST);
}

/* a command, for a volume or for the adapter (C 627-656, 6305-6361). The list of memory is there or comes afterwards */
static void fill(UInt8 *block, UInt32 handle, UInt8 kind, bool out, UInt8 flagsHigh, UInt8 flagsLow, const UInt8 *command, UInt32 bytes,
                 UInt32 pieces)
{
    put32(block + BLOCK_HANDLE, handle);
    put32(block + BLOCK_BYTES, bytes);
    put32(block + BLOCK_READ_BYTES, 0);
    put32(block + BLOCK_LIST_BYTES, pieces * PIECE_ALL);
    put32(block + BLOCK_READ_LIST_BYTES, 0);
    bzero(block + BLOCK_PACKET, PACKET_BYTES);
    block[BLOCK_KIND] = kind;
    block[BLOCK_FLAGS_HIGH] = flagsHigh | (out ? HIGH_WRITE : 0);
    block[BLOCK_FLAGS_LOW] = flagsLow;
    memcpy(block + BLOCK_COMMAND, command, 16);
    put32(block + STATUS + STATUS_CODE, 0);
    put32(block + STATUS + STATUS_RESIDUAL, 0);
}

static void addPiece(UInt8 *block, UInt32 at, UInt64 address, UInt32 bytes, bool out, bool last)
{
    UInt8 *piece = block + LIST + at * PIECE_ALL;

    put32(piece + PIECE_FLAGS, (out ? PIECE_WRITE : PIECE_READ) | (last ? PIECE_LAST : 0));
    put32(piece + PIECE_BYTES, bytes);
    put64(piece + PIECE_ADDRESS, address);
}

/* what to do about a status code (C 6127-6197; H 113-129) */
enum Verdict { GOOD, AGAIN, LATER, START, RESET, FAIL };
static Verdict judge(UInt32 code)
{
    switch (code & 0xffffff00) {
    case CODE_SYNC_REQUIRED:
        return AGAIN;
    case CODE_START_REQUIRED:
        return START;
    case CODE_RESET_REQUIRED:
        return RESET;
    case CODE_DEVICE_STATUS:            /* with SCSI's status in the last byte: BUSY, TASK SET FULL */
        return (code & 0xff) == 0x08 || (code & 0xff) == 0x28 ? LATER : AGAIN;
    }
    switch (code >> 24) {               /* the sense key */
    case 0: case 1:
        return GOOD;
    case 2:
        return LATER;
    case 4: case 6: case 0xb:
        return AGAIN;
    default:
        return FAIL;
    }
}

/* ---- the adapter ----------------------------------------------------------------------------------------------------------- */

#define super IOService
OSDefineMetaClassAndStructors(org_106power_PowerNVIPR, IOService)

/* The one place where a command goes to the adapter; REQUEST is written nowhere else. The block is judged as it stands in memory, not by
 * what the caller meant */
IOReturn org_106power_PowerNVIPR::send(const UInt8 *block, UInt64 bus, const org_106power_PowerNVIPRDisk *disk)
{
    const UInt8 *command = block + BLOCK_COMMAND, *piece = block + LIST;
    UInt32 handle = get32(block + BLOCK_HANDLE), bytes = get32(block + BLOCK_BYTES), list = get32(block + BLOCK_LIST_BYTES);
    UInt32 left = bytes, i;
    bool out = (block[BLOCK_FLAGS_HIGH] & HIGH_WRITE) != 0;
    const char *why = 0;
    const Order *is = 0;

    for (i = 0; i < sizeof(orders) / sizeof(orders[0]) && !is; i++)
        if (orders[i].opcode == command[0] && orders[i].kind == block[BLOCK_KIND] && orders[i].toVolume == (disk != 0) &&
            (command[orders[i].at] & orders[i].mask) == orders[i].value)
            is = &orders[i];
    if (!is)
        why = "not one of the driver's commands";
    else if (disk ? !handle || handle == ADAPTER_HANDLE || handle != disk->handle || disk->isGone() : handle != ADAPTER_HANDLE)
        why = "not for whom it is";
    else if (out != (is->data == OUT) || (is->data == NONE) != !bytes || (list == 0) != !bytes || list > PIECES * PIECE_ALL ||
             list % PIECE_ALL)
        why = "its data are not the command's";
    else {
        for (i = 0; i < list && !why; i += PIECE_ALL) {
            UInt32 length = get32(piece + i + PIECE_BYTES), flags = is->data == OUT ? PIECE_WRITE : PIECE_READ;

            if (i + PIECE_ALL == list)
                flags |= PIECE_LAST;
            if (get32(piece + i + PIECE_FLAGS) != flags || !length || length > left)
                why = "its list of memory is not the command's";
            left -= length;
        }
        if (!why && left)
            why = "its list of memory is too short";
        if (!why && is->who != ALL)
            why = is->who == NOT_NEVER ? (disk->forbidden(disk->number) ? "this volume is only read" : 0) : disk->mayNot(command, bytes);
    }
    if (why) {
        IOLog(NAME "%s: command 0x%02x (%s) is not sent: %s\n", disk ? disk->called() : "adapter", command[0], is ? is->name : "?", why);
        return kIOReturnNotPermitted;
    }
    __asm__ volatile ("sync" : : : "memory");           /* the block is in memory before the adapter hears of it */
    set64(REQUEST, bus | REQUEST_256 | (list > 128 ? REQUEST_512 : 0));
    return kIOReturnSuccess;
}

/* one store of eight bytes: the adapter takes the address with it */
void org_106power_PowerNVIPR::set64(UInt32 at, UInt64 value)
{
    *(volatile UInt64 *)(registers + at) = OSSwapInt64(value);
    OSSynchronizeIO();
}

/* no interrupts any more; `low`: which of the lower half are dropped too (C 726-749) */
void org_106power_PowerNVIPR::quiet(UInt32 low)
{
    set64(MASK, ~0ULL);
    set(CLEAR_HIGH, ~0U);
    set(CLEAR_LOW, low);
    get(SENSE_HIGH);
}

/* the self-test clears the card's configuration, and Linux's driver writes it back whole (C 7896) */
void org_106power_PowerNVIPR::keepConfiguration(void)
{
    UInt8 at;
    UInt32 i;

    for (i = 0; i < 64; i++)
        configuration[i] = card->configRead32(4 * i);
    at = 0;
    capability = card->findPCICapability(kIOPCIMSICapability, &at) ? at : 0;
    at = 0;
    express = card->findPCICapability(kIOPCIPCIExpressCapability, &at) ? at : 0;
}

void org_106power_PowerNVIPR::restoreConfiguration(void)
{
    static const UInt8 controls[] = { 0x08, 0x10, 0x28 };       /* of the device, the link, the device's second */
    UInt32 i;

    for (i = 0; express && i < sizeof(controls); i++) {
        UInt32 at = express + controls[i], word = configuration[at / 4];

        card->configWrite16(at, (UInt16)word);          /* a word's lower half is at the lower address */
    }
    for (i = 15; i > 1; i--)
        if (i != 2 && card->configRead32(4 * i) != configuration[i])
            card->configWrite32(4 * i, configuration[i]);
    if (capability) {
        /* the address of 32 or 64 bits, the data, and the mask where there is one */
        UInt32 control = configuration[capability / 4] >> 16, words = (control & 0x80 ? 3 : 2) + (control & 0x100 ? 1 : 0);

        for (i = 1; i <= words; i++)
            card->configWrite32(capability + 4 * i, configuration[capability / 4 + i]);
        card->configWrite16(capability + 2, (UInt16)control);
    }
    card->configWrite16(kIOPCIConfigCommand, (UInt16)configuration[1]);
}

/* in the interrupt itself. A message says all there is to say. The line stays up until its cause is masked or cleared, and it may be
 * another device's (C 5338-5417, 5535-5542) */
bool org_106power_PowerNVIPR::interrupt(OSObject *owner, IOFilterInterruptEventSource *)
{
    org_106power_PowerNVIPR *self = (org_106power_PowerNVIPR *)owner;

    if (self->line) {
        UInt32 low = self->get(SENSE_LOW), high;

        if (low == 0xffffffff)
            return false;
        low &= ~self->get(MASK_LOW);
        high = self->get(SENSE_HIGH) & ~self->get(MASK_HIGH);
        if (!low && !high)
            return false;
        if (low & LOW_ANSWERS)
            self->set(CLEAR_LOW, LOW_ANSWERS);
        if (high || (low & ~LOW_ANSWERS))
            self->set64(MASK, (UInt64)high << 32 | (low & ~LOW_ANSWERS));
        if (low & LOW_ERRORS)
            OSBitOrAtomic(low & LOW_ERRORS, &self->errors);
        self->get(SENSE_LOW);
    }
    OSIncrementAtomic((volatile SInt32 *)&self->heard);
    self->signal->interruptOccurred(0, 0, 0);
    return false;
}

bool org_106power_PowerNVIPR::interruptAt(int index)
{
    if (source) {
        source->disable();
        workLoop->removeEventSource(source);
        source->release();
    }
    source = IOFilterInterruptEventSource::filterInterruptEventSource(this, nothing, interrupt, card, index);
    if (!source || workLoop->addEventSource(source) != kIOReturnSuccess)
        return false;
    source->enable();
    return true;
}

/* whether an interrupt the adapter is told to make arrives (C 9325-9368) */
bool org_106power_PowerNVIPR::hears(void)
{
    UInt32 before, i;

    quiet(~LOW_OPERATIONAL);
    set(UNMASK_LOW, LOW_DEBUG);
    get(MASK_HIGH);
    before = heard;
    set(SENSE_LOW, LOW_DEBUG);
    get(SENSE_HIGH);
    for (i = 0; i < 1000 && heard == before; i++)
        IOSleep(1);
    quiet(~LOW_OPERATIONAL);
    return heard != before;
}

bool org_106power_PowerNVIPR::listenTo(void)
{
    int index, type;
    UInt8 at = 0;

    /* Linux leaves the sixteen messages of MSI-X on, and with them the card sends no other interrupt. IOPCIFamily uses MSI */
    if (card->findPCICapability(kIOPCIMSIXCapability, &at)) {
        UInt16 control = card->configRead16(at + 2);

        if (control & 0x8000) {
            card->configWrite16(at + 2, control & ~0x8000);
            IOLog(NAME "%s: MSI-X was on and is off now\n", card->getName());
        }
    }
    for (index = 0; card->getInterruptType(index, &type) == kIOReturnSuccess && !(type & kIOInterruptTypePCIMessaged); index++)
        ;
    if (card->getInterruptType(index, &type) == kIOReturnSuccess) {
        if (interruptAt(index) && hears()) {
            IOLog(NAME "%s: interrupts by message\n", card->getName());
            return true;
        }
        IOLog(NAME "%s: no interrupt by message arrives, the line is tried\n", card->getName());
    }
    line = true;
    index = interruptAt(0);
    card->configWrite16(kIOPCIConfigCommand, card->configRead16(kIOPCIConfigCommand) & ~0x0400);     /* INTx may be disabled */
    if (index && hears()) {
        IOLog(NAME "%s: interrupts by the line\n", card->getName());
        return true;
    }
    deaf = true;
    IOLog(NAME "%s: no interrupt arrives: the timer looks for answers, which is slow\n", card->getName());
    return source != 0;
}

/* the adapter stops what it does, tests itself and starts anew (C 8172-8194, 8144-8158, 7970-7997, 7891-7910) */
bool org_106power_PowerNVIPR::reset(void)
{
    UInt32 i;

    quiet(~0U);
    set(ALERT_LOW, ALERT_RESET);
    for (i = 0; i <= CRITICAL_MILLISECONDS / ALERT_MILLISECONDS; i++) {
        IOSleep(ALERT_MILLISECONDS);
        if (!(get(SENSE_HIGH) & HIGH_CRITICAL_OPERATION))
            break;
    }
    set(ALERT_LOW, ALERT_SELF_TEST);
    IOSleep(SELF_TEST_MILLISECONDS);                    /* no access to the card in this time */
    restoreConfiguration();
    set(ENDIAN_SWAP, ENDIAN_SWAP_KEY);
    get(ENDIAN_SWAP);
    if (get(SENSE_LOW) == 0xffffffff) {
        IOLog(NAME "%s: reset: its registers do not answer\n", card->getName());
        return false;
    }
    IOLog(NAME "%s: reset done, sense 0x%08x%08x, feedback 0x%08x\n", card->getName(), (unsigned)get(SENSE_HIGH),
          (unsigned)get(SENSE_LOW), (unsigned)get(STAGE));
    return true;
}

/* to "operational", through the stages of its start when it is not there already (C 7630-7688, 7571-7618, 5338-5376) */
bool org_106power_PowerNVIPR::startAdapter(void)
{
    UInt64 begun = milliseconds(), end = 0;
    UInt32 low, stage = 0, time;
    bool first = true;

    bzero(shared.bytes + QUEUE_AT, QUEUE * 4);
    place = 0;
    turn = 1;
    told = 0;
    OSBitAndAtomic(0, &errors);
    set(ENDIAN_SWAP, ENDIAN_SWAP_KEY);
    get(ENDIAN_SWAP);
    if (get(SENSE_LOW) & LOW_OPERATIONAL) {
        set(UNMASK_LOW, LOW_ERRORS | LOW_ANSWERS);
        get(MASK_HIGH);
        IOLog(NAME "%s: it is operational already\n", card->getName());
        return true;
    }
    set(ALERT_LOW, alert);
    set64(UNMASK, (UInt64)HIGH_STAGE_CHANGE << 32 | LOW_ERRORS | LOW_ANSWERS | LOW_OPERATIONAL);
    get(MASK_HIGH);
    for (;; IOSleep(5)) {
        low = get(SENSE_LOW);
        if (low == 0xffffffff) {
            IOLog(NAME "%s: start: its registers do not answer\n", card->getName());
            return false;
        }
        if (low & LOW_ERRORS) {
            unitCheck = (low & LOW_UNIT_CHECK) != 0;
            IOLog(NAME "%s: start: it stops with sense 0x%08x, feedback 0x%08x\n", card->getName(), (unsigned)low, (unsigned)get(STAGE));
            return false;
        }
        if (low & LOW_OPERATIONAL)
            break;
        if (first || (get(SENSE_HIGH) & HIGH_STAGE_CHANGE)) {
            set(CLEAR_HIGH, HIGH_STAGE_CHANGE);
            get(SENSE_HIGH);
            stage = get(STAGE);
            time = stage & STAGE_SECONDS;
            time = !time ? STAGE_USUAL : time < STAGE_LEAST ? STAGE_LEAST : time > STAGE_MOST ? STAGE_MOST : time;
            if ((stage & STAGE_NAME) == STAGE_UNKNOWN)
                time = STAGE_UNNAMED;
            end = milliseconds() + time * 1000ULL;
            first = false;
            IOLog(NAME "%s: start: feedback 0x%08x, up to %u s\n", card->getName(), (unsigned)stage, (unsigned)time);
        }
        if (milliseconds() > end) {
            IOLog(NAME "%s: start: feedback 0x%08x stays\n", card->getName(), (unsigned)stage);
            return false;
        }
    }
    set64(MASK, (UInt64)HIGH_STAGE_CHANGE << 32 | LOW_OPERATIONAL);
    set(UNMASK_LOW, LOW_ERRORS | LOW_ANSWERS);          /* the interrupt of the line masks what it finds */
    get(MASK_HIGH);
    IOLog(NAME "%s: it is operational after %u ms\n", card->getName(), (unsigned)(milliseconds() - begun));
    return true;
}

/* what the adapter has written down about its stop (C 7741-7795, 2760-2773) */
void org_106power_PowerNVIPR::readUnitCheck(void)
{
    UInt8 *message = data();
    UInt32 table[DUMP_WORDS], from = get(MAILBOX), bytes, i;

    for (i = 0; i < DUMP_WORDS; i++) {
        set(DUMP_ADDRESS, from + 4 * i);
        table[i] = get(DUMP_DATA);
    }
    if (table[DUMP_STATE] != DUMP_READY || !(table[DUMP_FLAGS] & DUMP_VALID)) {
        IOLog(NAME "%s: it stopped and says nothing about it (0x%08x at 0x%08x)\n", card->getName(), (unsigned)table[DUMP_STATE],
              (unsigned)from);
        return;
    }
    bytes = table[DUMP_END] < MESSAGE_ALL ? table[DUMP_END] : MESSAGE_ALL;
    bzero(message, MESSAGE_ALL);
    for (i = 0; i < bytes / 4; i++) {
        set(DUMP_ADDRESS, table[DUMP_START] + 4 * i);
        put32(message + 4 * i, get(DUMP_DATA));
    }
    logMessage(message);
}

UInt8 *org_106power_PowerNVIPR::data(void)
{
    return shared.bytes + DATA_AT;
}

/* one command by itself, whose data go through data(), and its answer. The answer queue is looked at here, whether interrupts come or not.
 * With `code` the caller judges an error itself. A command that is not answered leaves the adapter in need of a reset */
IOReturn org_106power_PowerNVIPR::ask(const org_106power_PowerNVIPRDisk *disk, UInt8 kind, const UInt8 *command, UInt32 bytes, bool out,
                                      UInt32 seconds, UInt32 *code)
{
    UInt8 *block = shared.bytes + BLOCKS_AT;
    const char *whom = disk ? disk->called() : "adapter";
    UInt64 end = milliseconds() + seconds * 1000ULL;
    UInt32 fault, result, i;
    IOReturn status;

    if (bytes > DATA_BYTES)
        return kIOReturnBadArgument;
    if (!out)
        bzero(data(), bytes);
    fill(block, disk ? disk->handle : ADAPTER_HANDLE, kind, out, disk ? HIGH_NO_LINK | HIGH_SYNC_COMPLETE : 0,
         disk ? LOW_ALIGNED | LOW_SIMPLE : 0, command, bytes, bytes ? 1 : 0);
    if (bytes)
        addPiece(block, 0, shared.bus + DATA_AT, bytes, out, true);
    answered = false;
    status = send(block, shared.bus + BLOCKS_AT, disk);
    if (status != kIOReturnSuccess)
        return status;
    for (i = 0; collect(), !answered; i++) {
        fault = faults();
        if (fault || milliseconds() > end) {
            IOLog(NAME "%s: command 0x%02x %s, 0x%08x\n", whom, command[0], fault ? "stops the adapter" : "is not answered",
                  (unsigned)fault);
            unitCheck |= fault != 0xffffffff && (fault & LOW_UNIT_CHECK);
            wanted = true;
            return fault ? kIOReturnDeviceError : kIOReturnTimeout;
        }
        if (i < 50)
            IODelay(20);
        else
            IOSleep(1);
    }
    result = get32(block + STATUS + STATUS_CODE);
    if (code)
        *code = result;
    if (judge(result) == GOOD)
        return kIOReturnSuccess;
    if (!code)
        IOLog(NAME "%s: command 0x%02x fails with 0x%08x\n", whom, command[0], (unsigned)result);
    return kIOReturnIOError;
}

/* tells the adapter where its answers go, and asks who it is (C 7402-7472, 7205-7390) */
bool org_106power_PowerNVIPR::introduce(void)
{
    UInt8 command[16];
    char vendor[9], product[17];
    UInt64 bus = shared.bus + QUEUE_AT;

    bzero(command, sizeof(command));
    command[0] = SET_ANSWER_QUEUE;
    command[1] = 1;                                     /* the address has 64 bits */
    write(command + 2, 4, bus);
    write(command + 7, 2, QUEUE * 4);
    write(command + 10, 4, bus >> 32);
    if (ask(0, KIND_ADAPTER, command, 0, false, ORDER_TIME) != kIOReturnSuccess)
        return false;

    bzero(command, sizeof(command));
    command[0] = INQUIRY;
    command[4] = 0x64;                                  /* struct ipr_ioa_vpd, H 752-757 */
    if (ask(0, KIND_SCSI, command, command[4], false, ORDER_TIME) != kIOReturnSuccess)
        return false;
    strlcpy(vendor, (const char *)data() + 8, sizeof(vendor));
    strlcpy(product, (const char *)data() + 16, sizeof(product));

    command[1] = 1;
    command[2] = 3;                                     /* struct ipr_inquiry_page3, H 759-772 */
    command[4] = 0x18;
    if (ask(0, KIND_SCSI, command, command[4], false, ORDER_TIME) != kIOReturnSuccess)
        return false;
    IOLog(NAME "%s: %s %s, firmware %08x\n", card->getName(), vendor, product, (unsigned)number(data() + 12, 4));
    return true;
}

/* the volumes, with the handle each has from now on (C 7102-7132, 7011-7090, 1184-1193) */
bool org_106power_PowerNVIPR::readTable(void)
{
    const UInt32 room = TABLE_HEAD + TABLE_ENTRIES_MOST * ENTRY_ALL;
    UInt8 command[16];
    const UInt8 *table = data(), *entry;
    UInt32 entries, i, n, kinds[7] = { 0, 0, 0, 0, 0, 0, 0 };

    bzero(command, sizeof(command));
    command[0] = QUERY_CONFIGURATION;
    write(command + 6, 3, room);
    if (ask(0, KIND_ADAPTER, command, room, false, ORDER_TIME) != kIOReturnSuccess)
        return false;
    entries = (UInt32)number(table + TABLE_ENTRIES, 2);
    if (entries > TABLE_ENTRIES_MOST)
        entries = TABLE_ENTRIES_MOST;
    if (table[TABLE_FLAGS] & TABLE_FIRMWARE_WANTED)
        IOLog(NAME "%s: the adapter wants its firmware loaded, which this driver does not do\n", card->getName());
    for (n = 0; n < count; n++)
        disks[n]->seen = false;
    for (i = 0, entry = table + TABLE_HEAD; i < entries; i++, entry += ENTRY_ALL) {
        kinds[entry[ENTRY_TYPE] < 6 ? entry[ENTRY_TYPE] : 6]++;
        if (entry[ENTRY_TYPE] != TYPE_VOLUME)
            continue;
        for (n = 0; n < count; n++)
            if (disks[n]->device == number(entry + ENTRY_DEVICE, 8) && disks[n]->lun == number(entry + ENTRY_LUN, 8))
                break;
        if (n < count)
            disks[n]->take(entry);
        else if (operating)
            IOLog(NAME "%s: a volume that was not there at the start is left alone until the next\n", card->getName());
        else if (count == VOLUMES)
            IOLog(NAME "%s: a volume beyond the %d this driver offers is left alone\n", card->getName(), VOLUMES);
        else if ((disks[count] = org_106power_PowerNVIPRDisk::withEntry(this, count, entry)))
            count++;
        else {
            IOLog(NAME "%s: no memory for volume 0:2:%u\n", card->getName(), (unsigned)count);
            return false;                               /* one left out would give its number to the next */
        }
    }
    for (n = 0; n < count; n++)
        if (!disks[n]->seen)
            disks[n]->lose("the adapter has it no more");
    IOLog(NAME "%s: %u resources: volumes %u; not used: disks %u, SCSI devices %u, disks of another adapter %u, SATA %u, arrays %u, others %u\n",
          card->getName(), (unsigned)entries, (unsigned)kinds[2], (unsigned)kinds[0], (unsigned)kinds[1], (unsigned)kinds[3],
          (unsigned)kinds[4], (unsigned)kinds[5], (unsigned)kinds[6]);
    return true;
}

/* lets the adapter use the disks it has, of whatever make: Linux's driver says so after each reset, with the first disk as the
 * example (C 6535-6597). It changes nothing on a disk or in an array */
bool org_106power_PowerNVIPR::support(void)
{
    UInt8 command[16], *what = data();
    const UInt8 *entry = what + TABLE_HEAD, *inquiry;
    UInt32 entries = (UInt32)number(what + TABLE_ENTRIES, 2), i;
    UInt8 names[24];

    for (i = 0;; i++, entry += ENTRY_ALL) {
        if (i == entries || i == TABLE_ENTRIES_MOST)
            return true;
        inquiry = entry + ENTRY_INQUIRY;
        if (entry[ENTRY_TYPE] == TYPE_ARRAY_DISK || entry[ENTRY_TYPE] == TYPE_REMOTE_ARRAY_DISK ||
            (entry[ENTRY_TYPE] == TYPE_SCSI && !(inquiry[0] & 0x1f) && !(inquiry[1] & 0x80)))
            break;
    }
    memcpy(names, inquiry + 8, sizeof(names));
    bzero(what, 44);                                    /* struct ipr_supported_device, H 475-481 */
    write(what, 2, 44);
    what[3] = 1;
    memcpy(what + 4, names, sizeof(names));
    bzero(command, sizeof(command));
    command[0] = SET_SUPPORTED;
    command[1] = SUPPORT_ALL;
    write(command + 7, 2, 44);
    return ask(0, KIND_ADAPTER, command, 44, true, SUPPORT_TIME) == kIOReturnSuccess;
}

bool org_106power_PowerNVIPR::bringUp(bool hard)
{
    if (hard || unitCheck) {
        if (!reset())
            return false;
        if (unitCheck) {
            unitCheck = false;
            IOSleep(UNIT_CHECK_MILLISECONDS);
            readUnitCheck();
            if (!reset())
                return false;
        }
    }
    if (!startAdapter() || !introduce() || !readTable() || !support())
        return false;
    alert |= ALERT_START_AGAIN;
    return true;
}

bool org_106power_PowerNVIPR::bringUpAgain(bool hard)
{
    int i;

    for (i = 0; i <= RESETS; i++) {
        wanted = politely = false;
        if (bringUp(hard))
            return true;
        IOLog(NAME "%s: not started, try %d of %d\n", card->getName(), i + 1, RESETS + 1);
        hard = true;
    }
    quiet(~0U);
    IOLog(NAME "%s: given up\n", card->getName());
    return false;
}

/* gives the adapter the blocks into which it can put messages (C 1056-1099, 6502-6512) */
void org_106power_PowerNVIPR::listen(UInt32 which)
{
    UInt8 command[16];
    int i;

    for (i = 0; i < MESSAGES; i++) {
        UInt32 at = BLOCKS_AT + (1 + i) * BLOCK, room = MESSAGES_AT + i * MESSAGE_ROOM;

        if (!(which & 1 << i))
            continue;
        bzero(command, sizeof(command));
        command[0] = TAKE_MESSAGE;
        command[1] = i < MESSAGES / 2 ? MESSAGE_LOG : MESSAGE_CHANGE;
        write(command + 7, 2, MESSAGE_ALL);
        bzero(shared.bytes + room, MESSAGE_ALL);
        fill(shared.bytes + at, ADAPTER_HANDLE, KIND_MESSAGE, false, 0, 0, command, MESSAGE_ALL, 1);
        addPiece(shared.bytes + at, 0, shared.bus + room, MESSAGE_ALL, false, true);
        send(shared.bytes + at, shared.bus + at, 0);
    }
}

/* messages have come; the blocks go back for the next (C 1409-1428, 2548-2578) */
void org_106power_PowerNVIPR::hear(UInt32 which)
{
    int i;

    for (i = 0; i < MESSAGES; i++) {
        const UInt8 *message = shared.bytes + MESSAGES_AT + i * MESSAGE_ROOM;
        UInt32 code = get32(shared.bytes + BLOCKS_AT + (1 + i) * BLOCK + STATUS + STATUS_CODE);

        if (!(which & 1 << i))
            continue;
        if (code) {
            refused++;
            if (code != CODE_ENDED_BY_HOST && running)
                IOLog(NAME "%s: the place for a message comes back with 0x%08x\n", card->getName(), (unsigned)code);
            continue;
        }
        refused = 0;
        if (i >= MESSAGES / 2)
            change(message);
        else if (message[MESSAGE_WHAT] == WHAT_ERROR) {
            logMessage(message);
            if (get32(message + LOG_CODE) == CODE_RESET_REQUIRED)
                wanted = politely = true;
        }
    }
    if (running && refused < 2 * MESSAGES)
        listen(which);
}

void org_106power_PowerNVIPR::logMessage(const UInt8 *message)
{
    char path[3 * 8 + 1], text[LOG_TEXT_BYTES + 1];
    const UInt8 *from = message + LOG_PATH;
    int i, length = 0;

    /* as Linux prints it: 00-0C-02 (C 1213-1224) */
    for (i = 0; i < 8 && (!i || from[i] != 0xff); i++)
        length += snprintf(path + length, sizeof(path) - length, i ? "-%02X" : "%02X", from[i]);
    text[0] = 0;
    /* the layouts that begin with a sentence (H 968-972, 1066-1076) */
    if (message[MESSAGE_LAYOUT] == 0x17 || message[MESSAGE_LAYOUT] == 0x30 || message[MESSAGE_LAYOUT] == 0x41) {
        strlcpy(text, (const char *)message + LOG_TEXT, sizeof(text));
        for (i = 0; text[i]; i++)
            if (text[i] < ' ' || text[i] > '~')
                text[i] = '.';
    }
    IOLog(NAME "%s: the adapter reports 0x%08x for %s, layout 0x%02x%s%s%s\n", card->getName(), (unsigned)get32(message + LOG_CODE), path,
          message[MESSAGE_LAYOUT], message[MESSAGE_LOST] ? ", others are lost" : "", text[0] ? ": " : "", text);
}

/* a disk, an array or a volume has come, gone or got another state (C 1340-1397) */
void org_106power_PowerNVIPR::change(const UInt8 *message)
{
    const UInt8 *entry = message + MESSAGE_BODY;
    UInt32 handle = get32(entry + ENTRY_HANDLE), n;
    UInt64 device = number(entry + ENTRY_DEVICE, 8), lun = number(entry + ENTRY_LUN, 8);

    for (n = 0; n < count; n++) {
        bool same = disks[n]->device == device && disks[n]->lun == lun;

        if (disks[n]->isGone())
            continue;
        if (message[MESSAGE_WHAT] == WHAT_REMOVED ? disks[n]->handle == handle : disks[n]->handle == handle && !same)
            disks[n]->lose("the adapter has taken it away");
        else if (same)
            disks[n]->take(entry);
        else
            continue;
        return;
    }
    if (entry[ENTRY_TYPE] == TYPE_VOLUME && message[MESSAGE_WHAT] != WHAT_REMOVED)
        IOLog(NAME "%s: a volume that was not there at the start is left alone until the next\n", card->getName());
}

/* takes what is new in the answer queue; an answer is there when its last bit has the value of this round (C 5426-5473) */
UInt32 org_106power_PowerNVIPR::reap(UInt64 *done)
{
    const volatile UInt32 *queue = (const volatile UInt32 *)(shared.bytes + QUEUE_AT);
    UInt32 found = 0, answer, index;

    while (((answer = queue[place]) & ANSWER_TOGGLE) == turn) {
        index = answer >> ANSWER_SHIFT;
        if (index < ADMIN)
            done[index / SLOTS] |= 1ULL << (index % SLOTS);
        else if (index == ADMIN)
            answered = true;
        else if (index < BLOCKS)
            told |= 1U << (index - ADMIN - 1);
        else {
            IOLog(NAME "%s: an answer to no request, 0x%08x\n", card->getName(), (unsigned)answer);
            wanted = true;
        }
        if (++place == QUEUE) {
            place = 0;
            turn ^= 1;
        }
        found++;
    }
    __asm__ volatile ("lwsync" : : : "memory");         /* the statuses are read after their answers */
    return found;
}

UInt32 org_106power_PowerNVIPR::collect(void)
{
    UInt64 done[VOLUMES];
    UInt32 found, which, n;

    bzero(done, sizeof(done));
    found = reap(done);
    for (n = 0; n < VOLUMES; n++)
        if (done[n]) {
            if (n < count)
                disks[n]->ended(done[n]);
            else
                wanted = true;
        }
    which = told;
    told = 0;
    if (which)
        hear(which);
    return found;
}

/* bits of the interrupt register that say that the adapter has stopped; all of them: it is not there */
UInt32 org_106power_PowerNVIPR::faults(void)
{
    UInt32 now = get(SENSE_LOW);

    if (now == 0xffffffff)
        return now;
    return (now & LOW_ERRORS) | OSBitAndAtomic(0, &errors);
}

/* on the work loop: the adapter is reset and gets its requests once more (C 8516-8562) */
void org_106power_PowerNVIPR::repair(const char *why)
{
    UInt8 command[16];
    UInt32 n;
    bool works;

    running = false;
    for (n = 0; n < count; n++)
        disks[n]->hold();
    IOLog(NAME "%s: %s: it is reset\n", card->getName(), why);
    collect();                                          /* what it has still done */
    if (politely && !unitCheck) {
        bzero(command, sizeof(command));
        command[0] = SHUT_DOWN;
        command[1] = SHUT_DOWN_SHORT;
        ask(0, KIND_ADAPTER, command, 0, false, SHORT_SHUTDOWN_TIME);
    }
    works = bringUpAgain(true);
    for (n = 0; works && n < count; n++)
        disks[n]->cacheAgain();
    for (n = 0; n < count; n++)
        disks[n]->recover(works);
    refused = 0;
    running = works;
    if (works)
        listen((1 << MESSAGES) - 1);
    for (n = 0; n < count; n++)
        disks[n]->resume();
    IOLog(NAME "%s: %s\n", card->getName(), works ? "it is there again" : "its volumes are lost");
}

void org_106power_PowerNVIPR::work(void)
{
    UInt32 fault;

    if (!running)
        return;
    fault = collect() ? OSBitAndAtomic(0, &errors) : faults();
    if (fault) {
        unitCheck = fault != 0xffffffff && (fault & LOW_UNIT_CHECK);
        repair(fault == 0xffffffff ? "its registers do not answer" : unitCheck ? "it has stopped (unit check)" : fault & LOW_NO_QUEUE ?
               "it has no answer queue" : "it has a fault");
    } else if (wanted)
        repair(politely ? "it asks for a reset" : "a command needs it");
}

void org_106power_PowerNVIPR::work(OSObject *owner, IOInterruptEventSource *, int)
{
    ((org_106power_PowerNVIPR *)owner)->work();
}

void org_106power_PowerNVIPR::watch(void)
{
    if (OSCompareAndSwap(0, 1, &armed))
        timer->setTimeoutMS(deaf ? DEAF_PERIOD : PERIOD);
}

void org_106power_PowerNVIPR::tick(OSObject *owner, IOTimerEventSource *)
{
    org_106power_PowerNVIPR *self = (org_106power_PowerNVIPR *)owner;
    UInt32 before = self->heard, found, n;
    bool again = false, overdue = false;

    OSCompareAndSwap(1, 0, &self->armed);
    if (!self->running)
        return;                                         /* what waits is sent by resume(), which arms the timer */
    found = self->collect();
    if (found && !self->deaf && !self->late && self->heard == before && before == self->hush) {
        self->late = true;
        IOLog(NAME "%s: answers were there and no interrupt had come for them\n", self->card->getName());
    }
    self->hush = self->heard;
    for (n = 0; n < self->count; n++)
        again |= self->disks[n]->tick(&overdue);
    if (again)
        self->watch();
    if (overdue)
        self->repair("a request is not answered");
    else if (self->wanted || (!found && self->faults()))
        self->work();
}

/* ---- the end --------------------------------------------------------------------------------------------------------------- */

/* The kernel gives the drivers 30 s for a shutdown, then it calls the platform (iokit/Kernel/IOPlatformExpert.cpp, PEHaltRestart); a
 * cache can take longer. While an adapter writes its cache the platform's function waits. Not in a debugger or a panic */
static volatile SInt32 halting;
static int (*goOff)(unsigned int type);

static int hold(unsigned int type)
{
    while (halting && !ml_at_interrupt_context() && ml_get_interrupts_enabled())
        IOSleep(10);
    return goOff ? goOff(type) : -1;
}

/* on the work loop: what runs is waited for, then the adapter writes its cache to the disks and is left as after a reset (C 9849-9879) */
IOReturn org_106power_PowerNVIPR::halt(void)
{
    UInt64 begun = milliseconds();
    UInt8 command[16];
    UInt32 code = 0, n, i;
    IOReturn status;
    bool busy = true, overdue = false;
    int tries;

    if (!running)
        return kIOReturnNotReady;
    while (busy && milliseconds() < begun + VOLUME_TIME * 1000ULL) {
        collect();
        work();                                         /* a fault is repaired first */
        if (!running)
            return kIOReturnNotResponding;
        for (n = 0, busy = false; n < count; n++)
            busy |= disks[n]->tick(&overdue);
        if (busy)
            IOSleep(1);
    }
    running = false;
    for (n = 0; n < count; n++) {
        disks[n]->hold();
        disks[n]->lose(0);
    }
    if (busy)
        IOLog(NAME "%s: requests are left at the shutdown\n", card->getName());
    bzero(command, sizeof(command));
    command[0] = SHUT_DOWN;
    command[1] = SHUT_DOWN_WHOLLY;
    status = ask(0, KIND_ADAPTER, command, 0, false, SHUTDOWN_TIME, &code);
    for (tries = 0; status != kIOReturnSuccess && tries < 1 && bringUpAgain(true); tries++)
        status = ask(0, KIND_ADAPTER, command, 0, false, SHUTDOWN_TIME, &code);
    if (status == kIOReturnSuccess)
        IOLog(NAME "%s: shut down, its cache is on the disks, after %u ms\n", card->getName(), (unsigned)(milliseconds() - begun));
    else
        IOLog(NAME "%s: NOT shut down, 0x%08x: its cache may not be on the disks\n", card->getName(), (unsigned)code);
    quiet(~0U);
    set(ALERT_LOW, ALERT_RESET);
    for (i = 0; i <= CRITICAL_MILLISECONDS / ALERT_MILLISECONDS; i++) {
        IOSleep(ALERT_MILLISECONDS);
        if (!(get(SENSE_HIGH) & HIGH_CRITICAL_OPERATION))
            break;
    }
    set(ALERT_LOW, ALERT_SELF_TEST);
    IOSleep(SELF_TEST_MILLISECONDS);
    return status;
}

IOReturn org_106power_PowerNVIPR::halt(OSObject *owner, void *, void *, void *, void *)
{
    return ((org_106power_PowerNVIPR *)owner)->halt();
}

void org_106power_PowerNVIPR::systemWillShutdown(IOOptionBits specifier)
{
    OSIncrementAtomic(&halting);
    if (PE_halt_restart != hold) {
        goOff = PE_halt_restart;
        PE_halt_restart = hold;
    }
    gate->runAction(halt);
    OSDecrementAtomic(&halting);
    super::systemWillShutdown(specifier);
}

/* ---- the start ------------------------------------------------------------------------------------------------------------- */

/* one name of ipr_write: what is behind it, or 0 when it is none. Without a device id *device is 0 */
static const char *readName(const char *at, UInt32 *target, UInt64 *device)
{
    int digits;

    if (strncmp(at, "0:2:", 4))
        return 0;
    at += 4;
    for (*target = 0, digits = 0; *at >= '0' && *at <= '9' && digits < 3; at++, digits++)
        *target = 10 * *target + (*at - '0');
    if (!digits)
        return 0;
    *device = 0;
    if (*at == '@') {
        for (at++, digits = 0; digits < 17; at++, digits++) {
            int digit = *at >= '0' && *at <= '9' ? *at - '0' : *at >= 'a' && *at <= 'f' ? *at - 'a' + 10 :
                *at >= 'A' && *at <= 'F' ? *at - 'A' + 10 : -1;

            if (digit < 0)
                break;
            *device = *device << 4 | digit;
        }
        if (!digits || digits > 16 || !*device)
            return 0;
    }
    return *at == ',' && at[1] ? at + 1 : !*at ? at : 0;
}

bool org_106power_PowerNVIPR::start(IOService *provider)
{
    char named[256];
    const char *at;
    UInt32 low, masked, alerts, target, names, ids, n;
    UInt64 device;
    bool hard, moved = false;

    if (!super::start(provider) || !(card = OSDynamicCast(IOPCIDevice, provider)))
        return false;
    card->retain();
    card->setMemoryEnable(true);
    card->setBusMasterEnable(true);
    card->configWrite8(kIOPCIConfigCacheLineSize, 0x20);        /* C 144, 9482 */
    mapper = IOMapper::copyMapperForDevice(card);
    if (!mapper || !(map = card->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0))) {
        IOLog(NAME "%s: no %s\n", card->getName(), mapper ? "registers" : "mapper");
        return false;
    }
    registers = (volatile UInt8 *)map->getVirtualAddress();
    alert = ALERT_START;

    /* how it was left. Interrupts that are not masked, an alert or an error: something else had it, and it needs a reset (C 9572-9584) */
    set(ENDIAN_SWAP, ENDIAN_SWAP_KEY);
    get(ENDIAN_SWAP);
    low = get(SENSE_LOW);
    masked = get(MASK_LOW);
    alerts = get(ALERT_LOW);
    IOLog(NAME "%s: subsystem %04x:%04x, found with sense 0x%08x%08x, mask 0x%08x%08x, alerts 0x%08x, feedback 0x%08x\n", card->getName(),
          card->configRead16(kIOPCIConfigSubSystemVendorID), card->configRead16(kIOPCIConfigSubSystemID), (unsigned)get(SENSE_HIGH),
          (unsigned)low, (unsigned)get(MASK_HIGH), (unsigned)masked, (unsigned)alerts, (unsigned)get(STAGE));
    if (low == 0xffffffff) {
        IOLog(NAME "%s: its registers do not answer\n", card->getName());
        return false;
    }
    hard = !(masked & LOW_ANSWERS) || (alerts & ALERT_RESET) || (low & LOW_ERRORS);
    unitCheck = (low & LOW_UNIT_CHECK) != 0;

    workLoop = IOWorkLoop::workLoop();
    gate = IOCommandGate::commandGate(this);
    signal = IOInterruptEventSource::interruptEventSource(this, work);
    timer = IOTimerEventSource::timerEventSource(this, tick);
    if (!workLoop || !gate || !signal || !timer || workLoop->addEventSource(gate) != kIOReturnSuccess ||
        workLoop->addEventSource(signal) != kIOReturnSuccess || workLoop->addEventSource(timer) != kIOReturnSuccess ||
        !shared.make(mapper, SHARED)) {
        IOLog(NAME "%s: no memory\n", card->getName());
        return false;
    }
    signal->enable();
    for (n = 0; n <= MESSAGES; n++)
        found(shared.bytes + BLOCKS_AT + n * BLOCK, shared.bus + BLOCKS_AT + n * BLOCK, ADMIN + n);
    if (!listenTo())
        return false;
    keepConfiguration();                                        /* with the message's address in it */

    bzero(named, sizeof(named));
    if (!PE_parse_boot_argn("ipr_write", named, sizeof(named)))
        named[0] = 0;
    else {
        for (at = named, names = ids = 0; at && *at; names++) {
            at = readName(at, &target, &device);
            ids += at && device;
        }
        if (!at || !named[0] || (ids && ids != names) || strlen(named) >= sizeof(named) - 2) {
            IOLog(NAME "ipr_write is not a list of volumes such as 0:2:3@<device id>: nothing is written to\n");
            named[0] = 0;
        }
    }

    if (!bringUpAgain(hard))
        return false;
    for (n = 0; n < count; n++) {
        bool there = disks[n]->identify();

        if (!there && wanted && bringUpAgain(true))
            there = disks[n]->identify();
        if (!there) {
            if (wanted)
                return false;
            disks[n]->lose("it is not usable");
        }
        moved |= disks[n]->ofAIX && !org_106power_PowerNVIPRDisk::forbidden(n);
    }
    if (moved)
        IOLog(NAME "%s: a disk of AIX has another number than those known: the numbers have moved\n", card->getName());
    for (n = 0; n < count; n++)
        disks[n]->decide(named, moved);
    operating = true;
    running = true;
    listen((1 << MESSAGES) - 1);
    for (n = 0; n < count; n++)
        if (!disks[n]->isGone()) {
            disks[n]->registerService();
            disks[n]->waitQuiet(PATIENCE_SECONDS * 1000000000ULL);      /* so that disk0, disk1, ... are in the volumes' order */
        }
    PMinit();
    provider->joinPMtree(this);
    if (!getDepth(gIOPowerPlane))
        getPMRootDomain()->joinPMtree(this);
    if (!getDepth(gIOPowerPlane))
        IOLog(NAME "%s: it is NOT told of a shutdown: its cache stays with the adapter then\n", card->getName());
    registerService();
    return true;
}

void org_106power_PowerNVIPR::free(void)
{
    if (source) {
        source->disable();
        if (workLoop)
            workLoop->removeEventSource(source);
        source->release();
    }
    if (registers && shared.bytes)
        quiet(~0U);
    if (signal) {
        if (workLoop)
            workLoop->removeEventSource(signal);
        signal->release();
    }
    if (timer) {
        timer->cancelTimeout();
        if (workLoop)
            workLoop->removeEventSource(timer);
        timer->release();
    }
    if (gate) {
        if (workLoop)
            workLoop->removeEventSource(gate);
        gate->release();
    }
    if (card && shared.bytes)
        card->setBusMasterEnable(false);                        /* before its memory goes */
    for (UInt32 n = 0; n < count; n++) {
        disks[n]->detach(this);
        disks[n]->release();
    }
    shared.drop();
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

/* ---- a volume -------------------------------------------------------------------------------------------------------------- */

#undef super
#define super IOBlockStorageDevice
OSDefineMetaClassAndStructors(org_106power_PowerNVIPRDisk, IOBlockStorageDevice)

bool org_106power_PowerNVIPRDisk::forbidden(UInt32 number)
{
    for (UInt32 i = 0; i < sizeof(never) / sizeof(never[0]); i++)
        if (never[i] == number)
            return true;
    return false;
}

org_106power_PowerNVIPRDisk *org_106power_PowerNVIPRDisk::withEntry(org_106power_PowerNVIPR *adapter, UInt32 number, const UInt8 *entry)
{
    org_106power_PowerNVIPRDisk *disk = new org_106power_PowerNVIPRDisk;

    if (disk && disk->init(0) && disk->prepare(adapter, number, entry) && disk->attach(adapter)) {
        if (disk->start(adapter))
            return disk;
        disk->detach(adapter);
    }
    if (disk)
        disk->release();
    return 0;
}

/* a text of INQUIRY, filled up with blanks */
static void text(char *to, const UInt8 *from, int length)
{
    memcpy(to, from, length);
    to[length] = 0;
    while (length && (to[length - 1] == ' ' || !to[length - 1]))
        to[--length] = 0;
}

bool org_106power_PowerNVIPRDisk::prepare(org_106power_PowerNVIPR *itsAdapter, UInt32 itsNumber, const UInt8 *entry)
{
    const UInt8 *inquiry = entry + ENTRY_INQUIRY;
    int slot;

    adapter = itsAdapter;
    number = itsNumber;
    snprintf(name, sizeof(name), "0:2:%u", (unsigned)number);
    device = ::number(entry + ENTRY_DEVICE, 8);
    lun = ::number(entry + ENTRY_LUN, 8);
    text(vendor, inquiry + 8, 8);
    text(product, inquiry + 16, 16);
    text(revision, inquiry + 32, 4);
    last = &first;
    if (!(lock = IOSimpleLockAlloc()) || !memory.make(adapter->mapper, SLOTS * BLOCK))
        return false;
    for (slot = 0; slot < SLOTS; slot++) {
        commands[slot] = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, MAX_BYTES, IODMACommand::kBypassed, 0, 4,
                                                         adapter->mapper);
        if (!commands[slot])
            return false;
        found(memory.bytes + slot * BLOCK, memory.bus + slot * BLOCK, number * SLOTS + slot);
    }
    take(entry);
    return true;
}

/* the handle it has from now on */
void org_106power_PowerNVIPRDisk::take(const UInt8 *entry)
{
    IOSimpleLockLock(lock);
    handle = get32(entry + ENTRY_HANDLE);
    sync = true;                                        /* C 4846-4847 */
    asleep = false;
    seen = true;
    IOSimpleLockUnlock(lock);
}

/* Why a command that writes may not go to this volume, or 0. send() asks this last of all */
const char *org_106power_PowerNVIPRDisk::mayNot(const UInt8 *command, UInt32 bytes) const
{
    UInt64 block, count;

    if (forbidden(number))
        return "this volume is never written to";
    if (!writable)
        return "this volume is read-only";
    switch (command[0]) {
    case SYNCHRONIZE_CACHE:
        return 0;
    case WRITE_10:
        block = ::number(command + 2, 4);
        count = ::number(command + 7, 2);
        break;
    case WRITE_16:
        block = ::number(command + 2, 8);
        count = ::number(command + 10, 4);
        break;
    default:
        return "the command is unknown";
    }
    if (!count || block >= blocks || count > blocks - block || count * blockSize != bytes)
        return "the blocks are not the volume's";
    return 0;
}

static void transfer(UInt8 *command, bool out, bool through, UInt64 block, UInt32 count)
{
    bool wide = block + count > 0xffffffffULL || count > 0xffff;

    bzero(command, 16);
    command[0] = out ? (wide ? WRITE_16 : WRITE_10) : (wide ? READ_16 : READ_10);
    command[1] = out && through ? 0x08 : 0;             /* FUA */
    write(command + 2, wide ? 8 : 4, block);
    write(command + (wide ? 10 : 7), wide ? 4 : 2, count);
}

/* until the volume takes commands */
bool org_106power_PowerNVIPRDisk::getReady(void)
{
    UInt8 command[16];
    UInt32 code = 0;
    IOReturn status;
    int i;

    for (i = 0;; i++) {
        bzero(command, sizeof(command));
        command[0] = TEST_UNIT_READY;
        status = adapter->ask(this, KIND_SCSI, command, 0, false, VOLUME_TIME, &code);
        if (status == kIOReturnSuccess)
            return true;
        if (status != kIOReturnIOError || judge(code) == FAIL || judge(code) == RESET || i == NOT_READY_TRIES) {
            IOLog(NAME "%s: it does not get ready, 0x%08x\n", name, (unsigned)code);
            return false;
        }
        if (judge(code) == START) {
            if (forbidden(number)) {
                IOLog(NAME "%s: it wants START UNIT, which this volume does not get\n", name);
                return false;
            }
            command[0] = START_STOP_UNIT;
            command[4] = 1;
            if (adapter->ask(this, KIND_SCSI, command, 0, false, VOLUME_TIME) != kIOReturnIOError)
                continue;
        }
        if (i >= TRIES || judge(code) == LATER)
            IOSleep(1000);
    }
}

/* The caching page, as sd_read_cache_type() takes it (Linux 6.18.71 drivers/scsi/sd.c 3040-3206): no such page, no write cache. With an
 * answer that is neither the page nor its refusal the volume counts as one that has a cache */
bool org_106power_PowerNVIPRDisk::askCache(void)
{
    UInt8 command[16];
    const UInt8 *is = adapter->data();
    UInt32 code = 0, at;
    IOReturn status;

    cached = true;
    through = false;
    bzero(command, sizeof(command));
    command[0] = MODE_SENSE;
    command[2] = CACHING_PAGE;
    command[4] = 64;
    status = adapter->ask(this, KIND_SCSI, command, command[4], false, VOLUME_TIME, &code);
    at = 4 + is[3];
    if (status == kIOReturnSuccess && at + 3 <= 64 && (is[at] & 0x3f) == CACHING_PAGE) {
        cached = (is[at + 2] & 0x04) != 0;
        through = (is[2] & 0x10) != 0;
        protect = (is[2] & 0x80) != 0;
    } else if (status == kIOReturnIOError && (code & 0xffffff00) == CODE_INVALID_FIELD)
        cached = false;
    else if (status == kIOReturnSuccess || status == kIOReturnIOError)
        IOLog(NAME "%s: the caching page is not understood, 0x%08x: flushes are sent\n", name, (unsigned)code);
    else
        return false;
    return true;
}

/* for a volume that may be written to and says that it has no write cache: whether it refuses a flush as well. When it takes one, or fails
 * in another way, flushes are sent */
void org_106power_PowerNVIPRDisk::tryFlush(void)
{
    UInt8 command[16];
    UInt32 code = 0;

    if (!writable || cached)
        return;
    bzero(command, sizeof(command));
    command[0] = SYNCHRONIZE_CACHE;
    cached = adapter->ask(this, KIND_SCSI, command, 0, false, VOLUME_TIME, &code) != kIOReturnIOError ||
        (code & 0xffffff00) != CODE_INVALID_FIELD;
    if (cached)
        IOLog(NAME "%s: no caching page, but a flush ends with 0x%08x: flushes are sent\n", name, (unsigned)code);
    else
        IOLog(NAME "%s: no write cache: no caching page, and a flush is refused (0x%08x): what is written is on the disk\n", name,
              (unsigned)code);
}

/* the adapter has been reset while the system runs */
void org_106power_PowerNVIPRDisk::cacheAgain(void)
{
    if (gone || !writable || !cached)
        return;
    IOSimpleLockLock(lock);
    dropped = true;
    IOSimpleLockUnlock(lock);
    if (getReady() && askCache())
        tryFlush();
    else
        cached = true;
}

/* What the volume says of itself, after the adapter's start and before anything else knows of the volume. No command here writes */
bool org_106power_PowerNVIPRDisk::identify(void)
{
    static const UInt8 label[4] = { 0xc9, 0xc2, 0xd4, 0xc1 };
    UInt8 command[16];
    const UInt8 *is = adapter->data();

    if (!getReady())
        return false;
    bzero(command, sizeof(command));
    command[0] = SERVICE_ACTION_IN;
    command[1] = READ_CAPACITY_16;
    command[13] = 32;
    if (adapter->ask(this, KIND_SCSI, command, 32, false, VOLUME_TIME) != kIOReturnSuccess)
        return false;
    blocks = ::number(is, 8) + 1;
    blockSize = get32(is + 8);
    if (!blocks || (blockSize != 512 && blockSize != 4096)) {
        IOLog(NAME "%s: %lld blocks of %u bytes, left alone\n", name, blocks, (unsigned)blockSize);
        return false;
    }

    if (!askCache())
        return false;

    /* A disk of AIX begins with "IBMA" in EBCDIC, or has "_LVM" at sector 7 (Linux 6.18.71 block/partitions/msdos.c 67-71, aix.c
     * 10-11, 172). A volume whose begin cannot be read is not used */
    transfer(command, false, false, 0, 8);
    if (adapter->ask(this, KIND_SCSI, command, 8 * blockSize, false, VOLUME_TIME) != kIOReturnSuccess)
        return false;
    ofAIX = !memcmp(is, label, 4) || !memcmp(is + 7 * 512, "_LVM", 4) || !memcmp(is + 7 * blockSize, "_LVM", 4);
    return true;
}

/* here it is decided, once, whether the volume may be written to. `moved`: its number may be another volume's */
void org_106power_PowerNVIPRDisk::decide(const char *named, bool moved)
{
    const char *why = "not named in ipr_write", *at;
    UInt32 target;
    UInt64 wanted;
    bool may = false;

    writable = false;
    if (gone)
        return;
    for (at = named; at && *at; ) {
        at = readName(at, &target, &wanted);
        if (at && target == number) {
            may = wanted && wanted == device;           /* a number alone is not enough: it moves when a volume is missing */
            why = may ? 0 : wanted ? "ipr_write names another volume by this number" :
                moved ? "the numbers have moved, and it is named without device id" : "it is named without its device id";
        }
    }
    if (forbidden(number))
        why = "never written to";
    else if (ofAIX)
        why = "a disk of AIX, never written to";
    else if (may && protect)
        why = "write-protected by the adapter";
    writable = may && !why && !forbidden(number) && !ofAIX;
    tryFlush();
    describe();
    IOLog(NAME "%s: handle 0x%08x, device id %llx, %s %s, %lld blocks of %u bytes, write cache %s, AIX's label %s, %s%s%s\n", name,
          (unsigned)handle, device, vendor, product, blocks, (unsigned)blockSize, cached ? "on" : "off", ofAIX ? "yes" : "no",
          writable ? "WRITABLE" : "read-only (", writable ? "" : why, writable ? "" : ")");
}

/* for the registry, where the family looks for the limits of a request */
void org_106power_PowerNVIPRDisk::describe(void)
{
    OSDictionary *is = OSDictionary::withCapacity(4), *link = OSDictionary::withCapacity(2);
    struct { OSDictionary *in; const char *key, *value; } texts[] = {
        { is, kIOPropertyVendorNameKey, vendor },
        { is, kIOPropertyProductNameKey, product },
        { is, kIOPropertyProductRevisionLevelKey, revision },
        { link, kIOPropertyPhysicalInterconnectTypeKey, kIOPropertyPhysicalInterconnectTypeSerialAttachedSCSI },
        { link, kIOPropertyPhysicalInterconnectLocationKey, kIOPropertyInternalKey },
    };
    const struct { const char *key; UInt64 value; } limits[] = {
        { kIOMaximumBlockCountReadKey, MAX_BYTES / blockSize }, { kIOMaximumBlockCountWriteKey, MAX_BYTES / blockSize },  /* newfs_hfs */
        { kIOMaximumByteCountReadKey, MAX_BYTES }, { kIOMaximumByteCountWriteKey, MAX_BYTES },
        { kIOMaximumSegmentCountReadKey, PIECES }, { kIOMaximumSegmentCountWriteKey, PIECES },
        { kIOMaximumSegmentByteCountReadKey, MAX_BYTES }, { kIOMaximumSegmentByteCountWriteKey, MAX_BYTES },
        { kIOMinimumSegmentAlignmentByteCountKey, 4 }, { kIOMaximumSegmentAddressableBitCountKey, 64 },
        { kIOCommandPoolSizeKey, SLOTS },
    };
    unsigned int i;

    for (i = 0; is && link && i < sizeof(texts) / sizeof(texts[0]); i++)
        if (OSString *value = OSString::withCString(texts[i].value)) {
            texts[i].in->setObject(texts[i].key, value);
            value->release();
        }
    for (i = 0; i < sizeof(limits) / sizeof(limits[0]); i++)
        setProperty(limits[i].key, limits[i].value, 64);
    setProperty("Volume", name);
    if (is) {
        setProperty(kIOPropertyDeviceCharacteristicsKey, is);
        is->release();
    }
    if (link) {
        setProperty(kIOPropertyProtocolCharacteristicsKey, link);
        link->release();
    }
}

void org_106power_PowerNVIPRDisk::free(void)
{
    for (int slot = 0; slot < SLOTS; slot++)
        if (commands[slot])
            commands[slot]->release();
    memory.drop();
    if (lock)
        IOSimpleLockFree(lock);
    super::free();
}

/* with the lock held: the command of a slot, from its request; its list of memory is there since build() */
void org_106power_PowerNVIPRDisk::order(int slot)
{
    const IPRRequest *request = requests[slot];
    UInt8 command[16];
    UInt32 bytes = 0;
    bool out = false;

    if (starting & 1ULL << slot) {
        bzero(command, sizeof(command));
        command[0] = START_STOP_UNIT;
        command[4] = 1;
    } else if (request->memory) {
        out = request->memory->getDirection() == kIODirectionOut;
        transfer(command, out, request->through && through, request->block, (UInt32)request->blocks);
        bytes = (UInt32)request->blocks * blockSize;
    } else {
        bzero(command, sizeof(command));
        command[0] = SYNCHRONIZE_CACHE;
    }
    fill(memory.bytes + slot * BLOCK, handle, KIND_SCSI, out, HIGH_NO_LINK | (sync ? HIGH_SYNC_COMPLETE : 0), LOW_ALIGNED | LOW_SIMPLE,
         command, bytes, bytes ? pieces[slot] : 0);
    sync = false;
}

/* the memory of a request, for the adapter */
IOReturn org_106power_PowerNVIPRDisk::build(int slot)
{
    const IPRRequest *request = requests[slot];
    UInt8 *block = memory.bytes + slot * BLOCK;
    IODMACommand::Segment64 some[16];
    IODMACommand *command = commands[slot];
    UInt64 done = 0, bytes = request->blocks * blockSize;
    UInt32 count, all = 0, i;
    IOReturn status;
    bool out;

    pieces[slot] = 0;
    if (!request->memory)
        return kIOReturnSuccess;
    out = request->memory->getDirection() == kIODirectionOut;
    status = command->setMemoryDescriptor(request->memory, false);
    if (status != kIOReturnSuccess)
        return status;
    status = command->prepare(0, bytes);
    if (status != kIOReturnSuccess) {
        command->clearMemoryDescriptor(false);
        return status;
    }
    while (done < bytes) {
        count = sizeof(some) / sizeof(some[0]);
        status = command->genIOVMSegments(&done, some, &count);
        if (status == kIOReturnSuccess && (!count || all + count > PIECES))
            status = kIOReturnMessageTooLarge;
        if (status != kIOReturnSuccess) {
            command->complete();
            command->clearMemoryDescriptor(false);
            return status;
        }
        for (i = 0; i < count; i++, all++)
            addPiece(block, all, some[i].fIOVMAddr, (UInt32)some[i].fLength, out, done >= bytes && i + 1 == count);
    }
    pieces[slot] = (UInt8)all;
    return kIOReturnSuccess;
}

/* with the lock held: to the adapter, or to those that wait for it */
IOReturn org_106power_PowerNVIPRDisk::issue(int slot)
{
    UInt64 bit = 1ULL << slot;
    IOReturn status;

    if (!adapter->running) {
        waiting |= bit;
        return kIOReturnSuccess;
    }
    order(slot);
    active |= bit;
    since[slot] = milliseconds();
    status = adapter->send(memory.bytes + slot * BLOCK, memory.bus + slot * BLOCK, this);
    if (status != kIOReturnSuccess)
        active &= ~bit;
    return status;
}

IOReturn org_106power_PowerNVIPRDisk::add(IOMemoryDescriptor *itsMemory, UInt64 block, UInt64 count, bool toMedium,
                                          IOStorageCompletion *completion)
{
    IPRRequest *request;

    if ((!itsMemory || itsMemory->getDirection() != kIODirectionIn) && (!writable || forbidden(number)))
        return kIOReturnNotWritable;
    request = IONew(IPRRequest, 1);
    if (!request)
        return kIOReturnNoMemory;
    request->next = 0;
    request->memory = itsMemory;
    request->block = block;
    request->blocks = count;
    request->through = toMedium;
    request->completion = *completion;
    request->status = kIOReturnSuccess;
    IOSimpleLockLock(lock);
    if (gone) {
        IOSimpleLockUnlock(lock);
        IODelete(request, IPRRequest, 1);
        return kIOReturnNotResponding;
    }
    *last = request;
    last = &request->next;
    IOSimpleLockUnlock(lock);
    pump();
    return kIOReturnSuccess;
}

/* gives the adapter what waits, in its order, while there are slots */
void org_106power_PowerNVIPRDisk::pump(void)
{
    IPRRequest *failed = 0;
    IOReturn status;
    bool sent = false;
    int slot;

    for (;;) {
        IOSimpleLockLock(lock);
        if (!first || !~taken) {
            IOSimpleLockUnlock(lock);
            break;
        }
        slot = __builtin_ctzl((unsigned long)~taken);
        taken |= 1ULL << slot;
        requests[slot] = first;
        tries[slot] = resets[slot] = 0;
        if (!(first = first->next))
            last = &first;
        IOSimpleLockUnlock(lock);

        status = build(slot);

        IOSimpleLockLock(lock);
        if (status == kIOReturnSuccess) {
            status = gone ? kIOReturnNotResponding : issue(slot);
            if (status != kIOReturnSuccess) {
                IOSimpleLockUnlock(lock);
                status = finish(slot, status);
                IOSimpleLockLock(lock);
            }
        }
        if (status != kIOReturnSuccess)
            failed = unload(slot, status, failed);
        else
            sent = true;
        IOSimpleLockUnlock(lock);
    }
    if (sent)
        adapter->watch();
    answer(failed);
}

/* the memory of a slot's request belongs to the adapter no more */
IOReturn org_106power_PowerNVIPRDisk::finish(int slot, IOReturn status)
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
IPRRequest *org_106power_PowerNVIPRDisk::unload(int slot, IOReturn status, IPRRequest *others)
{
    IPRRequest *request = requests[slot];

    requests[slot] = 0;
    taken &= ~(1ULL << slot);
    request->status = status;
    request->next = others;
    return request;
}

void org_106power_PowerNVIPRDisk::answer(IPRRequest *list)
{
    IPRRequest *request;

    while ((request = list)) {
        list = request->next;
        IOStorage::complete(&request->completion, request->status,
                            request->status == kIOReturnSuccess ? request->blocks * blockSize : 0);
        IODelete(request, IPRRequest, 1);
    }
}

/* the adapter has answered these slots */
void org_106power_PowerNVIPRDisk::ended(UInt64 done)
{
    IPRRequest *over = 0;

    IOSimpleLockLock(lock);
    done &= active;
    active &= ~done;
    IOSimpleLockUnlock(lock);
    for (; done; done &= done - 1) {
        int slot = __builtin_ctzl((unsigned long)done);
        UInt64 bit = 1ULL << slot;
        const UInt8 *status = memory.bytes + slot * BLOCK + STATUS;
        const IPRRequest *request = requests[slot];
        UInt32 code = get32(status + STATUS_CODE), residual = get32(status + STATUS_RESIDUAL);
        Verdict verdict = judge(code) == START && forbidden(number) ? FAIL : judge(code);
        /* the end of a START UNIT is not that of the request */
        IOReturn result = verdict == GOOD && !(starting & bit) ? kIOReturnSuccess : kIOReturnIOError;
        const char *what = !request->memory ? "flush" : request->memory->getDirection() == kIODirectionOut ? "write" : "read";

        if (verdict == GOOD && !(starting & bit) && request->memory && residual) {
            IOLog(NAME "%s: %s of %lld blocks at %lld is short by %u bytes\n", name, what, request->blocks, request->block,
                  (unsigned)residual);
            result = kIOReturnUnderrun;
        }
        if (verdict != GOOD || (starting & bit)) {
            bool again;

            /* the first and the last failure of a request are said */
            again = verdict != FAIL && ++tries[slot] <= (verdict == LATER || verdict == START ? NOT_READY_TRIES : TRIES);
            if (verdict != GOOD && (!again || (tries[slot] == 1 && !(verdict == START && asleep))))
                IOLog(NAME "%s: %s of %lld blocks at %lld ends with 0x%08x%s\n", name, what, request->blocks, request->block,
                      (unsigned)code, again ? ", tried again" : "");
            if (!request->memory && (code & 0xffffff00) == CODE_INVALID_COMMAND)
                result = kIOReturnUnsupported;
            if (again) {
                IOSimpleLockLock(lock);
                sync = true;
                if (starting & bit)                     /* the unit is started, or not: the request itself says it */
                    verdict = verdict == GOOD ? AGAIN : LATER;
                starting &= ~bit;
                if (verdict == START) {
                    starting |= bit;
                    asleep = true;                      /* said once after each reset, not for each request */
                }
                result = kIOReturnSuccess;
                if (gone)
                    result = kIOReturnNotResponding;
                else if (verdict == LATER)
                    later |= bit;
                else if (verdict == RESET) {
                    waiting |= bit;                     /* until the reset is over */
                    adapter->want();
                } else
                    result = issue(slot);
                IOSimpleLockUnlock(lock);
                adapter->watch();
                if (result == kIOReturnSuccess)
                    continue;
            }
        }
        result = finish(slot, result);
        IOSimpleLockLock(lock);
        starting &= ~bit;
        over = unload(slot, result, over);
        IOSimpleLockUnlock(lock);
    }
    pump();
    answer(over);
}

/* after `running` is false: no thread is between the look at it and the adapter any more */
void org_106power_PowerNVIPRDisk::hold(void)
{
    IOSimpleLockLock(lock);
    IOSimpleLockUnlock(lock);
}

/* the adapter has forgotten its requests. They wait, but for one that was with it at a reset before */
void org_106power_PowerNVIPRDisk::recover(bool works)
{
    UInt64 left, failed = 0;
    IPRRequest *over = 0, *request;
    int slot;

    IOSimpleLockLock(lock);
    gone |= !works;
    starting = 0;
    for (left = active; left; left &= left - 1)
        if (++resets[__builtin_ctzl((unsigned long)left)] > 1)
            failed |= left & -left;
    if (active)
        IOLog(NAME "%s: %d requests are done again, %d are not\n", name, gone ? 0 : bits(active & ~failed),
              bits(gone ? active : failed));
    waiting |= active | later;
    active = later = 0;
    if (gone) {
        failed = waiting;
        while ((request = first)) {
            first = request->next;
            request->status = kIOReturnNotResponding;
            request->next = over;
            over = request;
        }
        last = &first;
    }
    waiting &= ~failed;
    IOSimpleLockUnlock(lock);
    for (; failed; failed &= failed - 1) {
        slot = __builtin_ctzl((unsigned long)failed);
        IOReturn status = finish(slot, gone ? kIOReturnNotResponding : kIOReturnIOError);

        IOSimpleLockLock(lock);
        over = unload(slot, status, over);
        IOSimpleLockUnlock(lock);
    }
    answer(over);
}

/* the adapter is there again */
void org_106power_PowerNVIPRDisk::resume(void)
{
    IPRRequest *over = 0;
    IOReturn status;
    int slot;

    for (;;) {
        IOSimpleLockLock(lock);
        if (!waiting || !adapter->running) {
            IOSimpleLockUnlock(lock);
            break;
        }
        slot = __builtin_ctzl((unsigned long)waiting);
        waiting &= ~(1ULL << slot);
        status = issue(slot);
        IOSimpleLockUnlock(lock);
        if (status != kIOReturnSuccess) {
            status = finish(slot, status);
            IOSimpleLockLock(lock);
            over = unload(slot, status, over);
            IOSimpleLockUnlock(lock);
        }
    }
    adapter->watch();
    pump();
    answer(over);
}

/* once a second: whether there is anything to wait for, and whether a request waits too long */
bool org_106power_PowerNVIPRDisk::tick(bool *overdue)
{
    UInt64 now = milliseconds(), left;
    IPRRequest *over = 0;
    bool again;

    IOSimpleLockLock(lock);
    for (left = active; left; left &= left - 1)
        if (now > since[__builtin_ctzl((unsigned long)left)] + VOLUME_TIME * 1000ULL)
            *overdue = true;
    left = 0;
    if (now >= next) {
        left = later;
        later = 0;
        next = now + 1000;
    }
    IOSimpleLockUnlock(lock);
    for (; left; left &= left - 1) {
        int slot = __builtin_ctzl((unsigned long)left);

        IOSimpleLockLock(lock);
        IOReturn status = gone ? kIOReturnNotResponding : issue(slot);
        IOSimpleLockUnlock(lock);
        if (status != kIOReturnSuccess) {
            status = finish(slot, status);
            IOSimpleLockLock(lock);
            over = unload(slot, status, over);
            IOSimpleLockUnlock(lock);
        }
    }
    IOSimpleLockLock(lock);
    again = active || later;
    IOSimpleLockUnlock(lock);
    answer(over);
    return again;
}

/* no more requests; those the adapter has, it answers or its reset ends */
void org_106power_PowerNVIPRDisk::lose(const char *why)
{
    if (why && !gone)
        IOLog(NAME "%s: lost: %s\n", name, why);
    IOSimpleLockLock(lock);
    gone = true;
    IOSimpleLockUnlock(lock);
}

/* ---- what IOStorageFamily asks --------------------------------------------------------------------------------------------- */

IOReturn org_106power_PowerNVIPRDisk::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 nblks,
                                                       IOStorageAttributes *attributes, IOStorageCompletion *completion)
{
    if (!buffer || (buffer->getDirection() != kIODirectionIn && buffer->getDirection() != kIODirectionOut) ||
        nblks > MAX_BYTES / blockSize || block >= blocks || nblks > blocks - block)
        return kIOReturnBadArgument;
    if (!nblks) {
        IOStorage::complete(completion, kIOReturnSuccess, 0);
        return kIOReturnSuccess;
    }
    return add(buffer, block, nblks, attributes && (attributes->options & kIOStorageOptionForceUnitAccess), completion);
}

UInt32 org_106power_PowerNVIPRDisk::doGetFormatCapacities(UInt64 *capacities, UInt32 capacitiesMaxCount) const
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

void org_106power_PowerNVIPRDisk::wake(void *target, void *, IOReturn status, UInt64)
{
    Waiter *waiter = (Waiter *)target;

    IOLockLock(waiter->lock);
    waiter->status = status;
    waiter->done = true;
    IOLockWakeup(waiter->lock, waiter, true);
    IOLockUnlock(waiter->lock);
}

/* What was written before is on the medium when this comes back. Nothing is written to a read-only volume, and one without a write cache
 * holds nothing back (this file's head) */
IOReturn org_106power_PowerNVIPRDisk::doSynchronizeCache(void)
{
    Waiter waiter = { 0, false, kIOReturnSuccess };
    IOStorageCompletion completion = { &waiter, wake, 0 };
    IOReturn status = kIOReturnSuccess;
    bool lost;

    if (!writable)
        return kIOReturnSuccess;
    if (cached) {
        if (!(waiter.lock = IOLockAlloc()))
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
    }
    IOSimpleLockLock(lock);
    lost = dropped;
    dropped = false;
    IOSimpleLockUnlock(lock);
    if (lost) {
        IOLog(NAME "%s: the adapter was reset with a write cache on: what was written before may be lost, so this flush fails\n", name);
        status = kIOReturnIOError;
    }
    return status;
}
