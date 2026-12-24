/*
 * PowerNVDMA: the DMA addresses of one PCI host bridge of POWER8 (PHB3) as an IOMapper, for the 64-bit kernel.
 *
 * All devices of a bridge are in one partitionable endpoint, 0, and that has two windows (skiboot hw/phb3.c
 * phb3_map_pe_dma_window, _real; bit 59 of the bus address chooses):
 *   window 0, bus addresses 0 to 2 GiB: a table of translation control entries (TCE), one for each 4 KiB page. A device with
 *     32-bit addresses reaches any memory through it; IODMACommand asks for the addresses and enters the pages (kMapped).
 *   window 1, bus addresses with bit 59 set: all memory without a table, for devices with 64-bit addresses. A command that is
 *     kBypassed has bit 59 set in its addresses and costs nothing here.
 * The firmware layer has opened windows of its own for a 32-bit kernel; these take their place. The mapper is not the system's:
 * each bridge has one, a driver gets it by IOMapper::copyMapperForDevice() (property "iommu-parent", which IOPCIFamily hands
 * down from a bridge to its devices) and gives it to IODMACommand. A driver without one gets real addresses, which reach
 * nothing: the device's access is refused by the bridge.
 *
 * The pages of the table are given out in pieces of a power of two, at a multiple of their size. A free piece's first entry
 * holds its place in the list of its size; without its two permission bits an entry lets no device through, whatever else is
 * in it. Nothing here sleeps; with no piece left the answer is 0.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/OSAtomic.h>
#include "PowerNVDMA.h"

#define super IOMapper
OSDefineMetaClassAndStructors(org_106power_PowerNVDMA, IOMapper)

#define ENDPOINT	0ULL
#define WINDOW		0x80000000ULL			/* bus addresses of the table */
#define TCE_SHIFT	12
#define PAGES		((UInt32)(WINDOW >> TCE_SHIFT))
#define TABLE_SIZE	((UInt64)PAGES * sizeof(UInt64))
#define BYPASS		(1ULL << 59)
#define ALL_MEMORY	(1ULL << 49)			/* the bridges' own registers and windows lie above it */

/* skiboot include/opal-api.h */
#define OPAL_PCI_SET_PE			31
#define OPAL_PCI_SET_PELTV		32
#define OPAL_PCI_MAP_PE_DMA_WINDOW	44
#define OPAL_PCI_MAP_PE_DMA_WINDOW_REAL	45

/* a TCE */
#define TCE_READ	1ULL
#define TCE_WRITE	2ULL
#define TCE_VALID	(TCE_READ | TCE_WRITE)

/* a free piece's first entry */
#define FREE		(1ULL << 63)
#define freeEntry(order, prev, next)	(FREE | (UInt64)(order) << 56 | (UInt64)(prev) << 32 | (UInt64)(next) << 4)
#define freeOrder(entry)		((UInt32)((entry) >> 56) & 0x3f)
#define freePrev(entry)			((UInt32)((entry) >> 32) & 0xffffff)
#define freeNext(entry)			((UInt32)(entry) >> 4)

/* PHB_TCE_KILL drops what the bridge has read of the table: one entry by its address, or all of an endpoint (Linux
   arch/powerpc/platforms/powernv/pci-ioda.c, PHB3_TCE_KILL_INVAL_*) */
#define PHB_TCE_KILL	0x210
#define KILL_ENDPOINT	(1ULL << 62)
#define KILL_ONE	(1ULL << 61)
#define KILL_ONE_MAX	16				/* more than this are dropped by the endpoint */

/* ci.s */
extern "C" void powernv_ci_write(UInt32 high, UInt32 low, UInt32 dataHigh, UInt32 data, int size);

static bool opal(UInt32 token, UInt64 arguments[8])
{
    static const OSSymbol *call;
    SInt64 result = -1;

    if (!call && !(call = OSSymbol::withCStringNoCopy("ml_opal_call")))
        return false;
    if (IOService::getPlatform()->callPlatformFunction(call, false, (void *)(uintptr_t)token, arguments, &result, 0)
        != kIOReturnSuccess) {
        IOLog("PowerNVDMA: this kernel makes no OPAL calls\n");
        return false;
    }
    if (result)
        IOLog("PowerNVDMA: OPAL call %u for bridge %llu: %lld\n", (unsigned)token, arguments[0], result);
    return result == 0;
}

bool org_106power_PowerNVDMA::startForBridge(IOService *driver, IOService *node, UInt64 registers)
{
    org_106power_PowerNVDMA *me = new org_106power_PowerNVDMA;
    bool ok = false;

    if (!me)
        return false;
    if (me->init()) {
        me->registers = registers;
        if (me->attach(driver)) {
            ok = me->start(node) && node->setProperty("iommu-parent", me);
            if (!ok)
                me->detach(driver);
        }
    }
    me->release();
    return ok;
}

bool org_106power_PowerNVDMA::initHardware(IOService *provider)
{
    OSData *id = OSDynamicCast(OSData, provider->getProperty("ibm,opal-phbid"));
    UInt32 order;

    if (!id || id->getLength() != sizeof(bridge)) {
        IOLog("PowerNVDMA: %s: ibm,opal-phbid is missing\n", provider->getName());
        return false;
    }
    bcopy(id->getBytesNoCopy(), &bridge, sizeof(bridge));

    /* in one piece of real memory, at a multiple of its size */
    lock = IOSimpleLockAlloc();
    table = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionOutIn | kIOMemoryPhysicallyContiguous,
                                                             TABLE_SIZE, (ALL_MEMORY - 1) & ~(TABLE_SIZE - 1));
    if (!lock || !table) {
        IOLog("PowerNVDMA: no memory for the table of bridge %llu\n", bridge);
        return false;
    }
    entries = (volatile UInt64 *)table->getBytesNoCopy();
    bzero((void *)entries, TABLE_SIZE);

    /* page 0 is never given out: 0 says that there is none */
    for (order = 0; order < kMaxOrder; order++)
        link(1 << order, order);
    for (UInt32 page = PAGES; page > (1 << kMaxOrder); )
        link(page -= 1 << kMaxOrder, kMaxOrder);
    return openWindows();
}

bool org_106power_PowerNVDMA::openWindows(void)
{
    IOByteCount length;
    UInt64 address = table->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    UInt64 endpoint[8] = { bridge, ENDPOINT, 0, 0, 0, 0, 1 };	/* every bus, device and function; map it */
    UInt64 errors[8] = { bridge, ENDPOINT, ENDPOINT, 1 };
    UInt64 mapped[8] = { bridge, ENDPOINT, ENDPOINT << 1, 1, address, TABLE_SIZE, 1ULL << TCE_SHIFT };
    UInt64 real[8] = { bridge, ENDPOINT, ENDPOINT << 1 | 1, BYPASS, ALL_MEMORY };

    if (length < TABLE_SIZE || (address & (TABLE_SIZE - 1))) {
        IOLog("PowerNVDMA: the table of bridge %llu lies at 0x%llx, 0x%llx bytes in one piece\n", bridge, address,
              (UInt64)length);
        return false;
    }
    OSSynchronizeIO();
    if (!opal(OPAL_PCI_SET_PE, endpoint) || !opal(OPAL_PCI_SET_PELTV, errors))
        return false;
    given = true;
    if (!opal(OPAL_PCI_MAP_PE_DMA_WINDOW, mapped) || !opal(OPAL_PCI_MAP_PE_DMA_WINDOW_REAL, real))
        return false;
    forget(0, PAGES);
    IOLog("PowerNVDMA: bridge %llu: table at 0x%llx for bus addresses below 0x%llx, all memory from 0x%llx on\n", bridge,
          address, WINDOW, BYPASS);
    return true;
}

void org_106power_PowerNVDMA::free(void)
{
    if (table && !given)
        table->release();
    if (lock)
        IOSimpleLockFree(lock);
    super::free();
}

void org_106power_PowerNVDMA::link(UInt32 page, UInt32 order)
{
    UInt32 next = freePiece[order];

    if (next)
        entries[next] = freeEntry(order, page, freeNext(entries[next]));
    entries[page] = freeEntry(order, 0, next);
    freePiece[order] = page;
}

void org_106power_PowerNVDMA::unlink(UInt32 page, UInt32 order)
{
    UInt64 entry = entries[page];
    UInt32 prev = freePrev(entry), next = freeNext(entry);

    if (prev)
        entries[prev] = freeEntry(order, freePrev(entries[prev]), next);
    else
        freePiece[order] = next;
    if (next)
        entries[next] = freeEntry(order, prev, freeNext(entries[next]));
    entries[page] = 0;
}

/* powernv_ci_write lets every store before it go first */
void org_106power_PowerNVDMA::forget(UInt32 page, IOItemCount count)
{
    UInt64 address = registers + PHB_TCE_KILL, what;
    bool all = count > KILL_ONE_MAX;

    do {
        what = all ? KILL_ENDPOINT | ENDPOINT : KILL_ONE | (UInt64)page++ << TCE_SHIFT | ENDPOINT;
        powernv_ci_write((UInt32)(address >> 32), (UInt32)address, (UInt32)(what >> 32), (UInt32)what, 8);
    } while (!all && --count);
}

void org_106power_PowerNVDMA::check(ppnum_t addr, IOItemCount offset, IOItemCount count) const
{
    if (!addr || !count || addr >= PAGES || offset + count > PAGES - addr)
        panic("PowerNVDMA: pages 0x%llx + 0x%llx, 0x%llx are not of the table", (UInt64)addr, (UInt64)offset, (UInt64)count);
}

static UInt32 orderOf(IOItemCount pages)
{
    return pages > 1 ? 64 - __builtin_clzl(pages - 1) : 0;
}

ppnum_t org_106power_PowerNVDMA::iovmAlloc(IOItemCount pages)
{
    UInt32 order, found, page = 0;
    IOInterruptState state;

    if (!pages || pages > (1 << kMaxOrder))
        return 0;
    order = orderOf(pages);

    state = IOSimpleLockLockDisableInterrupt(lock);
    for (found = order; found <= kMaxOrder && !freePiece[found]; found++)
        ;
    if (found <= kMaxOrder) {
        page = freePiece[found];
        unlink(page, found);
        while (found > order) {
            found--;
            link(page + (1 << found), found);
        }
    }
    IOSimpleLockUnlockEnableInterrupt(lock, state);
    return page;
}

void org_106power_PowerNVDMA::iovmFree(ppnum_t addr, IOItemCount pages)
{
    UInt32 page = (UInt32)addr, order, pair;
    IOInterruptState state;
    UInt64 entry;

    if (!pages)
        return;
    check(addr, 0, pages);
    for (IOItemCount i = 0; i < pages; i++)
        entries[page + i] = 0;
    forget(page, pages);

    state = IOSimpleLockLockDisableInterrupt(lock);
    for (order = orderOf(pages); order < kMaxOrder; order++) {
        pair = page ^ (1 << order);
        entry = entries[pair];
        if (!(entry & FREE) || (entry & TCE_VALID) || freeOrder(entry) != order)
            break;
        unlink(pair, order);
        if (pair < page)
            page = pair;
    }
    link(page, order);
    IOSimpleLockUnlockEnableInterrupt(lock, state);
}

void org_106power_PowerNVDMA::iovmInsert(ppnum_t addr, IOItemCount offset, ppnum_t page)
{
    iovmInsert(addr, offset, &page, 1);
}

void org_106power_PowerNVDMA::iovmInsert(ppnum_t addr, IOItemCount offset, ppnum_t *pageList, IOItemCount pageCount)
{
    check(addr, offset, pageCount);
    for (IOItemCount i = 0; i < pageCount; i++)
        entries[addr + offset + i] = (UInt64)pageList[i] << TCE_SHIFT | TCE_VALID;
    forget((UInt32)(addr + offset), pageCount);
}

void org_106power_PowerNVDMA::iovmInsert(ppnum_t addr, IOItemCount offset, upl_page_info_t *pageList, IOItemCount pageCount)
{
    /* the page's number is the first thing in it, 64 bits; upl_phys_page(), which reads it, is not given to kexts */
    check(addr, offset, pageCount);
    for (IOItemCount i = 0; i < pageCount; i++)
        entries[addr + offset + i] = pageList[i].opaque[0] << TCE_SHIFT | TCE_VALID;
    forget((UInt32)(addr + offset), pageCount);
}

addr64_t org_106power_PowerNVDMA::mapAddr(IOPhysicalAddress addr)
{
    UInt64 entry;

    if (addr & BYPASS)
        return addr & ~BYPASS;
    entry = addr < WINDOW ? entries[addr >> TCE_SHIFT] : 0;
    if (!(entry & TCE_VALID))
        panic("PowerNVDMA: bus address 0x%llx is not mapped", (UInt64)addr);
    return (entry & ~0xfffULL) | (addr & 0xfff);
}

bool org_106power_PowerNVDMA::getBypassMask(addr64_t *mask) const
{
    *mask = BYPASS;
    return true;
}

/* the kernel enters the command's pages itself */
ppnum_t org_106power_PowerNVDMA::iovmAllocDMACommand(IODMACommand *command, IOItemCount pageCount)
{
    return iovmAlloc(pageCount);
}

void org_106power_PowerNVDMA::iovmFreeDMACommand(IODMACommand *command, ppnum_t addr, IOItemCount pageCount)
{
    iovmFree(addr, pageCount);
}
