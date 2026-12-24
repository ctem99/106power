/*
 * PowerNVE1000e: Intel's 82574L, a gigabit network card. PowerNVE1000e.cpp says how.
 */
#ifndef POWERNVE1000E_H
#define POWERNVE1000E_H

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IOMbufMemoryCursor.h>
#include <IOKit/pci/IOPCIDevice.h>

class org_106power_PowerNVE1000e : public IOEthernetController
{
    OSDeclareDefaultStructors(org_106power_PowerNVE1000e)

private:
    enum {
        PIECES = 256,                   /* descriptors in a ring; a page of them */
        PARTS = 16,                     /* pieces of memory a packet to send may lie in */
        ROOM = PARTS + 2                /* what one takes at most: its parts, a context, and one that stays free */
    };
    struct Descriptor { UInt64 address; UInt32 command, status; };      /* little-endian */
    struct Ring {
        IOBufferMemoryDescriptor *memory;
        volatile Descriptor *at;
        UInt64 address;                 /* as the card has it */
        mbuf_t packets[PIECES];         /* receiving: each one's; sending: with a packet's last descriptor */
    };

    IOPCIDevice *card;
    IOMemoryMap *map;
    volatile UInt8 *registers;
    UInt64 direct;                      /* what makes a memory's address one for the card */
    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *source;
    IOOutputQueue *queue;
    IOEthernetInterface *interface;
    IONetworkStats *stats;
    IOEthernetStats *etherStats;
    IOMbufNaturalMemoryCursor *sendCursor, *receiveCursor;
    IOEthernetAddress address;
    Ring sending, receiving;
    UInt32 nextToSend, nextSent, unsent;        /* unsent: descriptors the card has */
    UInt32 context;                     /* what the card's last checksum context was for, 0 for none */
    UInt32 nextReceived;
    UInt32 receiveControl;
    volatile UInt32 causes;             /* from the interrupt to the work loop */
    bool running, stalled;

    UInt32 get(UInt32 at) const { return OSReadLittleInt32(registers, at); }
    void set(UInt32 at, UInt32 value) { OSWriteLittleInt32(registers, at, value); OSSynchronizeIO(); }

    bool makeRing(Ring *ring);
    void freeRing(Ring *ring);
    void dropPackets(Ring *ring);
    void quiet(void);
    bool reset(void);
    void go(void);
    void setAddress(void);
    bool give(UInt32 at);
    UInt32 putContext(mbuf_t packet, UInt32 demand);
    void sent(void);
    void received(void);
    void link(void);
    bool publishMedia(void);
    static bool interrupt(OSObject *owner, IOFilterInterruptEventSource *source);
    static void work(OSObject *owner, IOInterruptEventSource *source, int count);

public:
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free(void);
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
    virtual IOReturn selectMedium(const IONetworkMedium *medium);
    virtual IOReturn getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput);
    virtual UInt32 getFeatures(void) const;
    virtual const OSString *newVendorString(void) const;
    virtual const OSString *newModelString(void) const;
};

#endif
