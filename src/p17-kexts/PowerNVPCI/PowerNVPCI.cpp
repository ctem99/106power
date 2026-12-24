/*
 * PowerNVPCI: the PCI host bridge of POWER8 (PHB3) as an IOPCIBridge.
 *
 * The provider is the node /pciex of the firmware layer (build/openbios-mini/patches/powernv/0030, pci.c), which has numbered
 * the buses, placed the BARs and opened the bridges. IOPCIBridge makes the devices from the node's children
 * (IOPCIFamily-110 IOPCIBridge.cpp probeBus); this class gives it configuration space and the memory window.
 *
 * Configuration space: the PHB's registers PHB_CONFIG_ADDRESS (0x140) and PHB_CONFIG_DATA (0x130), used as skiboot uses them
 * (hw/phb3.c PHB3_PCI_CFG_READ, include/phb3-regs.h lines 25-34): the address as one doubleword, enable, bus, device,
 * function, register and PE number, then the data little-endian, with the low address bits of the access. They lie near
 * 1 PiB, beyond the 32-bit page numbers of xnu-1228 (osfmk/mach/vm_types.h line 68), so ci.s reaches them by real address
 * with the cache-inhibited loads and stores of hypervisor state; the kernel must run with MSR[HV] set, as the port's does.
 *
 * The window must lie where the kernel can map it: below 4 GiB at equal PCI and processor addresses, or, with memory above
 * 2 GiB, where the kernel's system mapper says that these PCI addresses are (src/p6-xnu/patches/1401, 1402); the layer puts
 * one bridge's there. A bridge whose window lies elsewhere is left alone, with a line in the log.
 *
 * DMA: up to 2 GiB of memory the layer (0031) has put every device into one partitionable endpoint and shown it all RAM at
 * bus addresses equal to its own, so IOKit's physical addresses go into a device as they are. With more, the system mapper
 * enters the pages in the bridge's table (0050) and IOKit gives the drivers bus addresses. The legacy interrupts are
 * PowerNVXICS's.
 *
 * Built for the 64-bit kernel the window may lie anywhere, IOPCIFamily gives the devices' memory at its real address, and
 * every bridge has a mapper of its own for DMA, PowerNVDMA. IOPCIFamily then also gives every device that can send its
 * interrupts as messages a vector for that, and asks here for the message (message()): the bridge has an entry for each
 * message it takes, and entry n, which is vector n's, is the machine's interrupt "ibm,opal-msi-ranges" + n. A vector is one
 * device's in the whole machine, so of two bridges' entries n only one is in use. PowerNVXICS takes them from there.
 * Not here: messages on the 32-bit kernel, more than one for a device, error (EEH) handling.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/OSByteOrder.h>
#include "PowerNVPCI.h"
#ifdef __LP64__
#include "PowerNVDMA.h"
#endif

#define super IOPCIBridge
OSDefineMetaClassAndStructors(org_106power_PowerNVPCI, IOPCIBridge)

#define PHB_CONFIG_DATA		0x130
#define PHB_CONFIG_ADDRESS	0x140
#define PHB_CA_ENABLE		0x80000000	/* bit 0; the upper word also holds bus, device, function, register */

#define ROM_START		0xff000000

extern "C" {
/* ci.s: one cache-inhibited access of 1, 2, 4 or 8 bytes at the real address high:low */
UInt32 powernv_ci_read(UInt32 high, UInt32 low, int size);
void powernv_ci_write(UInt32 high, UInt32 low, UInt32 dataHigh, UInt32 data, int size);
}

#ifdef __LP64__
/* skiboot include/opal-api.h */
#define OPAL_SET_XIVE			19
#define OPAL_GET_XIVE			20
#define OPAL_PCI_SET_XIVE_PE		37
#define OPAL_GET_MSI_32			39
#define OPAL_GET_MSI_64			40

#define MSI_CONTROL_64			0x0080	/* in the capability's control word: takes an address of 64 bits */
#endif

static const UInt32 *cells(IOService *provider, const char *name, unsigned int count)
{
    OSData *data = OSDynamicCast(OSData, provider->getProperty(name));

    if (!data || data->getLength() < 4 * count)
        return 0;
    return (const UInt32 *)data->getBytesNoCopy();
}

/* PCI memory from bus on is what the kernel maps when a driver asks for these addresses */
static bool reached(UInt32 high, UInt32 low, UInt32 bus)
{
#ifdef __LP64__
    return true;
#else
    if (low != bus)
        return false;
    if (!high)
        return true;
    IOMapper::checkForSystemMapper();
    return IOMapper::gSystem && IOMapper::gSystem->mapAddr(bus) == ((addr64_t)high << 32 | low);
#endif
}

bool org_106power_PowerNVPCI::start(IOService *provider)
{
    const UInt32 *reg = cells(provider, "reg", 3);
    const UInt32 *ranges = cells(provider, "ranges", 7);	/* PCI 3 cells, processor 2, size 2 */
    const UInt32 *buses = cells(provider, "bus-range", 2);
    const UInt32 *pe = cells(provider, "ibm,opal-reserved-pe", 1);

    if (!reg || !ranges || !buses) {
        IOLog("PowerNVPCI: %s: reg, ranges or bus-range is missing\n", provider->getName());
        return false;
    }
    regsHigh = reg[0];
    regsLow = reg[1];
    if (ranges[5] || !reached(ranges[3], ranges[4], ranges[2])) {
        IOLog("PowerNVPCI: bridge at 0x%lx%08lx: its window at 0x%lx%08lx is out of this kernel's reach\n",
              (unsigned long)regsHigh, (unsigned long)regsLow, (unsigned long)ranges[3], (unsigned long)ranges[4]);
        return false;
    }
    windowStart = ranges[2];
    windowLength = ranges[6];
    firstBus = buses[0];
    lastBus = buses[1];
    reservedPE = pe ? pe[0] : 0;
    if (!(lock = IOSimpleLockAlloc()))
        return false;
    IOLog("PowerNVPCI: bridge at 0x%lx%08lx, buses %d to %d, window 0x%08lx + 0x%lx at 0x%lx%08lx\n",
          (unsigned long)regsHigh, (unsigned long)regsLow, firstBus, lastBus, (unsigned long)windowStart,
          (unsigned long)windowLength, (unsigned long)ranges[3], (unsigned long)ranges[4]);
#ifdef __LP64__
    const UInt32 *id = cells(provider, "ibm,opal-phbid", 2), *range = cells(provider, "ibm,opal-msi-ranges", 2);

    if (id && range) {
        number = (UInt64)id[0] << 32 | id[1];
        firstMessage = range[0];
        messages = range[1];
    }
    if (!org_106power_PowerNVDMA::startForBridge(this, provider, (UInt64)regsHigh << 32 | regsLow)) {
        IOLog("PowerNVPCI: no DMA, the bridge is left alone\n");
        return false;
    }
#endif
    if (!super::start(provider)) {
        IOLog("PowerNVPCI: IOPCIBridge did not start\n");
        return false;
    }
    return true;
}

bool org_106power_PowerNVPCI::publishNub(IOPCIDevice *nub, UInt32 index)
{
    UInt32 id = nub->configRead32(kIOPCIConfigVendorID);

    IOLog("PowerNVPCI: device %d.%d: %s, %04lx:%04lx\n", nub->getDeviceNumber(), nub->getFunctionNumber(), nub->getName(),
          (unsigned long)(id & 0xffff), (unsigned long)(id >> 16));
    return super::publishNub(nub, index);
}

bool org_106power_PowerNVPCI::configure(IOService *provider)
{
#ifndef __LP64__
    /* the platform expert has given 0xff000000 to the end to a Mac's ROM (xnu-1228.15.4 ApplePlatformExpert.cpp line 81),
       and a range that overlaps is refused whole */
    if (windowStart < ROM_START && windowLength > ROM_START - windowStart)
        windowLength = ROM_START - windowStart;
    if (!addBridgeMemoryRange(windowStart, windowLength, true)) {
        IOLog("PowerNVPCI: the window's addresses are taken\n");
        return false;
    }
#endif
    return super::configure(provider);
}

void org_106power_PowerNVPCI::free(void)
{
    if (lock)
        IOSimpleLockFree(lock);
    super::free();
}

UInt32 org_106power_PowerNVPCI::configAccess(IOPCIAddressSpace space, UInt32 offset, int size, bool write, UInt32 data)
{
    UInt32 address, low = regsLow + PHB_CONFIG_DATA + (offset & 3);
    IOInterruptState state;

    offset |= space.es.registerNumExtended << 8;
    address = PHB_CA_ENABLE | space.s.busNum << 20 | space.s.deviceNum << 15 | space.s.functionNum << 12 | (offset & 0xffc);

    state = IOSimpleLockLockDisableInterrupt(lock);
    powernv_ci_write(regsHigh, regsLow + PHB_CONFIG_ADDRESS, address, reservedPE << 16, 8);
    if (write)
        powernv_ci_write(regsHigh, low, 0, data, size);
    else
        data = powernv_ci_read(regsHigh, low, size);
    IOSimpleLockUnlockEnableInterrupt(lock, state);
    return data;
}

UInt32 org_106power_PowerNVPCI::configRead32(IOPCIAddressSpace space, UInt8 offset)
{
    return OSSwapInt32(configAccess(space, offset & 0xfc, 4, false, 0));
}

void org_106power_PowerNVPCI::configWrite32(IOPCIAddressSpace space, UInt8 offset, UInt32 data)
{
    configAccess(space, offset & 0xfc, 4, true, OSSwapInt32(data));
}

UInt16 org_106power_PowerNVPCI::configRead16(IOPCIAddressSpace space, UInt8 offset)
{
    return OSSwapInt16((UInt16)configAccess(space, offset & 0xfe, 2, false, 0));
}

void org_106power_PowerNVPCI::configWrite16(IOPCIAddressSpace space, UInt8 offset, UInt16 data)
{
    configAccess(space, offset & 0xfe, 2, true, OSSwapInt16(data));
}

UInt8 org_106power_PowerNVPCI::configRead8(IOPCIAddressSpace space, UInt8 offset)
{
    return configAccess(space, offset, 1, false, 0);
}

void org_106power_PowerNVPCI::configWrite8(IOPCIAddressSpace space, UInt8 offset, UInt8 data)
{
    configAccess(space, offset, 1, true, data);
}

/* a PHB3 has no I/O space */
IODeviceMemory *org_106power_PowerNVPCI::ioDeviceMemory(void)
{
    return 0;
}

/* the bridge is no device of its own bus; its root port is device 0 there */
IOPCIAddressSpace org_106power_PowerNVPCI::getBridgeSpace(void)
{
    IOPCIAddressSpace space;

    space.bits = 0;
    space.s.busNum = firstBus;
    return space;
}

UInt8 org_106power_PowerNVPCI::firstBusNum(void)
{
    return firstBus;
}

UInt8 org_106power_PowerNVPCI::lastBusNum(void)
{
    return lastBus;
}

#ifdef __LP64__
/* the message with which the device raises the vector: its address, low and high word, and its data. It goes to the thread to
   which the layer has given the bridge's four lines, whose interrupts follow those of the messages */
IOReturn org_106power_PowerNVPCI::message(IOPCIDevice *device, UInt32 vector, UInt32 *words)
{
    typedef org_106power_PowerNVDMA DMA;
    struct Answer { UInt64 address; UInt32 address32, data; UInt16 server; UInt8 priority; };
    IOBufferMemoryDescriptor *memory;
    IOByteCount length;
    IOReturn result = kIOReturnNoResources;
    volatile Answer *answer;
    UInt64 at;
    UInt8 offset = 0;
    bool wide;

    if (vector >= messages)
        return kIOReturnNoResources;
    wide = !device->findPCICapability(kIOPCIMSICapability, &offset) || (device->configRead16(offset + 2) & MSI_CONTROL_64);
    /* the firmware writes to real addresses */
    memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionOutIn | kIOMemoryPhysicallyContiguous,
                                                              sizeof(Answer), 0x0000fffffffffff8ULL);
    if (!memory)
        return kIOReturnNoMemory;
    answer = (volatile Answer *)memory->getBytesNoCopy();
    at = memory->getPhysicalSegment(0, &length, kIOMemoryMapperNone);

    UInt64 endpoint[8] = { number, DMA::ENDPOINT, vector };
    UInt64 ask[8] = { number, DMA::ENDPOINT, vector, 1, at + (wide ? offsetof(Answer, address) : offsetof(Answer, address32)),
                      at + offsetof(Answer, data) };
    UInt64 line[8] = { firstMessage + messages, at + offsetof(Answer, server), at + offsetof(Answer, priority) };

    if (DMA::opal(OPAL_PCI_SET_XIVE_PE, endpoint) && DMA::opal(wide ? OPAL_GET_MSI_64 : OPAL_GET_MSI_32, ask) &&
        DMA::opal(OPAL_GET_XIVE, line)) {
        UInt64 route[8] = { firstMessage + vector, answer->server, answer->priority };
        UInt64 address = wide ? answer->address : answer->address32;

        words[0] = (UInt32)address;
        words[1] = (UInt32)(address >> 32);
        words[2] = answer->data;
        if (DMA::opal(OPAL_SET_XIVE, route)) {
            IOLog("PowerNVPCI: %s: message 0x%x at 0x%llx is interrupt 0x%x, for thread 0x%x\n", device->getName(),
                  (unsigned)words[2], address, (unsigned)route[0], (unsigned)route[1] >> 2);
            result = kIOReturnSuccess;
        }
    }
    memory->release();
    return result;
}

IOReturn org_106power_PowerNVPCI::callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4)
{
    if (name && name->isEqualTo("GetMessagedInterruptAddress"))
        return message((IOPCIDevice *)p1, (UInt32)(uintptr_t)p3, (UInt32 *)p4);
    return super::callPlatformFunction(name, wait, p1, p2, p3, p4);
}
#endif
