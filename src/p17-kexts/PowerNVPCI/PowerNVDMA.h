/*
 * PowerNVDMA: the DMA addresses of one PCI host bridge of POWER8 (PHB3) as an IOMapper, for the 64-bit kernel.
 * PowerNVDMA.cpp says how.
 */
#ifndef POWERNVDMA_H
#define POWERNVDMA_H

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMapper.h>

class org_106power_PowerNVDMA : public IOMapper
{
    OSDeclareDefaultStructors(org_106power_PowerNVDMA)

private:
    enum { kMaxOrder = 14 };			/* the largest piece: 2^14 pages, 64 MiB */

    IOSimpleLock *lock;
    IOBufferMemoryDescriptor *table;
    volatile UInt64 *entries;
    UInt64 bridge, registers;			/* OPAL's number of the bridge; the real address of its registers */
    bool given;					/* the bridge has the table */
    UInt32 freePiece[kMaxOrder + 1];		/* the first free piece of 2^n pages, 0 for none */

    bool openWindows(void);
    void link(UInt32 page, UInt32 order);
    void unlink(UInt32 page, UInt32 order);
    void forget(UInt32 page, IOItemCount count);
    void check(ppnum_t addr, IOItemCount offset, IOItemCount count) const;

protected:
    virtual bool initHardware(IOService *provider);

public:
    static const UInt64 ENDPOINT = 0;		/* the partitionable endpoint that all devices of a bridge are in */

    /* a call of the firmware; false, with a line in the log, when it was not done */
    static bool opal(UInt32 token, UInt64 arguments[8]);

    /* node: the bridge's node in the device tree, whose property "iommu-parent" the mapper becomes */
    static bool startForBridge(IOService *driver, IOService *node, UInt64 registers);

    virtual void free(void);
    virtual ppnum_t iovmAlloc(IOItemCount pages);
    virtual void iovmFree(ppnum_t addr, IOItemCount pages);
    virtual void iovmInsert(ppnum_t addr, IOItemCount offset, ppnum_t page);
    virtual void iovmInsert(ppnum_t addr, IOItemCount offset, ppnum_t *pageList, IOItemCount pageCount);
    virtual void iovmInsert(ppnum_t addr, IOItemCount offset, upl_page_info_t *pageList, IOItemCount pageCount);
    virtual addr64_t mapAddr(IOPhysicalAddress addr);
    virtual bool getBypassMask(addr64_t *mask) const;
    virtual ppnum_t iovmAllocDMACommand(IODMACommand *command, IOItemCount pageCount);
    virtual void iovmFreeDMACommand(IODMACommand *command, ppnum_t addr, IOItemCount pageCount);
};

#endif
