/*
 * PowerNVBCM5719: one port of Broadcom's gigabit chip BCM5719. PowerNVBCM5719.cpp says how.
 */
#ifndef POWERNVBCM5719_H
#define POWERNVBCM5719_H

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IOMbufMemoryCursor.h>
#include <IOKit/pci/IOPCIDevice.h>

class org_106power_PowerNVBCM5719 : public IOEthernetController
{
    OSDeclareDefaultStructors(org_106power_PowerNVBCM5719)

private:
    enum {
        SENDS = 512,                    /* send descriptors; the chip has no other length (tg3.c TG3_TX_RING_SIZE) */
        STANDARD = 512,                 /* buffers for frames up to STANDARD_SIZE */
        JUMBO = 256,                    /* buffers for longer ones */
        RETURNS = 1024,                 /* frames the chip gives back: at least the two before together (guide 6.5.1.3) */
        STANDARD_SIZE = 1536,           /* bytes, with the frame's sum */
        JUMBO_SIZE = 9622,              /* a jumbo buffer's least length (guide 6.5.2.2) */
        LARGEST = 9018,                 /* the longest frame, with its sum: 9000 bytes of data */
        PARTS = 16,                     /* pieces of memory a packet to send may lie in */
        JUMBO_PARTS = 4,                /* addresses in a descriptor of a jumbo buffer */
        ROOM = 2 * PARTS + 2,           /* the descriptors a packet takes at most, and one that stays free */
        SPARE = 64                      /* bytes beside each send descriptor, for a piece that cannot be sent where it lies */
    };
    /* 32-bit words, big-endian as the chip is told to write them; their order is that of if_bgereg.h's structures */
    struct SendDescriptor { UInt32 high, low, lengthFlags, tag; };
    struct Buffer { UInt32 high, low, indexLength, flags, sums, errors, reserved, cookie; };
    struct JumboBuffer { UInt32 more[6], lengths, length3; Buffer first; };
    struct StatusBlock { UInt32 word, tag, standard, unused, indexes, jumbo, rest[10]; };
    /* what the chip and the driver share: one piece of memory that crosses no boundary of 4 GiB */
    struct Shared {
        StatusBlock status;
        UInt8 unused[PAGE_SIZE - sizeof(StatusBlock)];
        SendDescriptor sends[SENDS];
        Buffer standard[STANDARD];
        JumboBuffer jumbo[JUMBO];
        Buffer returns[RETURNS];
        UInt8 spare[SENDS][SPARE];
    };
    struct Producer {
        mbuf_t *packets;
        UInt32 count, next, mailbox;    /* next: the place that gets the next buffer */
    };
    enum Kind { STARTING, STOPPING };

    IOPCIDevice *card;
    IOMemoryMap *map, *apeMap;
    volatile UInt8 *registers, *ape;
    IOBufferMemoryDescriptor *memory;
    IODMACommand *command;              /* the addresses of memory */
    volatile Shared *shared;
    UInt64 sharedAddress;               /* as the chip has it */
    UInt64 direct;                      /* what makes a packet's address one for the chip */
    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *source;
    IOTimerEventSource *timer;
    IOOutputQueue *queue;
    IOEthernetInterface *interface;
    IONetworkStats *stats;
    IOEthernetStats *etherStats;
    IOMbufNaturalMemoryCursor *sendCursor, *receiveCursor;
    IOEthernetAddress address;

    UInt32 chip, bridge, function;      /* the chip's revision; OPAL's number of the host bridge it is behind; which of its ports this is */
    UInt32 firmware;                    /* the boot code's word on the port, 0 without boot code */
    UInt32 phy;
    UInt8 expressCapability, messageCapability;
    bool byMessage, managed;            /* managed: the chip's management processor has firmware */
    bool running, stalled, linked, silent, apeDeaf;

    mbuf_t sending[SENDS];              /* with a packet's last descriptor */
    mbuf_t standardPackets[STANDARD], jumboPackets[JUMBO];
    Producer standard, jumbo;
    UInt32 nextToSend, nextSent, nextReturned;
    UInt32 lastTag;                     /* of the status block, what the work loop has done */
    volatile UInt32 filterTag;          /* the same for the interrupt by the line */
    UInt32 largest;                     /* the longest frame now, with its sum */
    UInt32 multicast[4];
    bool promiscuous;
    UInt32 sentFrames;                  /* since the chip's start, for a workaround of its read engine */
    bool lengthsLimited;
    UInt32 watched, idle, quietTicks;   /* the timer's: where sending stood, for how long, and messages that did not come */

    UInt32 get(UInt32 at) const { return OSReadLittleInt32(registers, at); }
    void set(UInt32 at, UInt32 value) { OSWriteLittleInt32(registers, at, value); OSSynchronizeIO(); }
    void put(UInt32 at, UInt32 value) { set(at, value); get(at); }              /* has reached the chip */
    void setBits(UInt32 at, UInt32 bits) { set(at, get(at) | bits); }
    UInt32 apeGet(UInt32 at) const { return OSReadLittleInt32(ape, at); }
    void apeSet(UInt32 at, UInt32 value) { OSWriteLittleInt32(ape, at, value); OSSynchronizeIO(); }
    UInt32 memoryGet(UInt32 at) const;
    void memorySet(UInt32 at, UInt32 value);
    UInt64 where(size_t offset) const { return sharedAddress + offset; }
    UInt32 freeToSend(void) const { return SENDS - 1 - (nextToSend - nextSent) % SENDS; }

    void refuse(const char *why);
    void say(const char *what);

    /* the management processor */
    UInt32 apeBit(UInt32 lock) const;
    UInt32 apePhyLock(void) const;
    bool apeLock(UInt32 lock);
    void apeUnlock(UInt32 lock);
    void apeTell(Kind kind);
    void apeStart(void);

    /* the PHY */
    bool phyAccess(UInt32 word, UInt16 *value);
    UInt16 phyGet(UInt32 at);
    void phySet(UInt32 at, UInt16 value);
    UInt16 phyShadow(UInt32 which);
    void phyExtended(UInt32 device, UInt32 at, UInt16 value);
    void phyStart(void);
    void link(void);

    /* the chip */
    bool wake(void);
    bool reset(void);
    bool stopBlock(UInt32 at, UInt32 enable);
    void stopChip(void);
    bool startChip(void);
    void setRing(UInt32 at, UInt64 host, UInt32 lengthFlags);
    void setAddress(void);
    void setFilter(void);
    void quiet(void);

    bool makeShared(void);
    bool give(Producer *ring, mbuf_t packet);
    bool fill(Producer *ring, UInt32 size);
    void dropPackets(void);
    UInt32 pieces(mbuf_t packet, UInt64 *where, UInt32 *length, UInt32 count, const IOPhysicalSegment *from);
    void sent(void);
    void received(void);
    void poll(void);
    void troubles(void);
    bool up(void);
    void down(void);
    void tick(void);
    bool publishMedia(void);
    static bool interrupt(OSObject *owner, IOFilterInterruptEventSource *source);
    static void work(OSObject *owner, IOInterruptEventSource *source, int count);
    static void ticked(OSObject *owner, IOTimerEventSource *timer);
    static IOReturn shutDown(OSObject *owner, void *, void *, void *, void *);

public:
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free(void);
    virtual IOReturn registerWithPolicyMaker(IOService *policyMaker);
    virtual void systemWillShutdown(IOOptionBits specifier);

    virtual bool createWorkLoop(void);
    virtual IOWorkLoop *getWorkLoop(void) const;
    virtual IOOutputQueue *createOutputQueue(void);
    virtual bool configureInterface(IONetworkInterface *netif);
    virtual IOReturn enable(IONetworkInterface *netif);
    virtual IOReturn disable(IONetworkInterface *netif);
    virtual UInt32 outputPacket(mbuf_t packet, void *param);

    virtual IOReturn getHardwareAddress(IOEthernetAddress *result);
    virtual IOReturn setHardwareAddress(const IOEthernetAddress *wanted);
    virtual IOReturn setMulticastMode(bool active);
    virtual IOReturn setMulticastList(IOEthernetAddress *list, UInt32 count);
    virtual IOReturn setPromiscuousMode(bool active);
    virtual IOReturn getMaxPacketSize(UInt32 *size) const;
    virtual IOReturn setMaxPacketSize(UInt32 size);
    virtual IOReturn selectMedium(const IONetworkMedium *medium);
    virtual IOReturn getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput);
    virtual UInt32 getFeatures(void) const;
    virtual const OSString *newVendorString(void) const;
    virtual const OSString *newModelString(void) const;
};

#endif
