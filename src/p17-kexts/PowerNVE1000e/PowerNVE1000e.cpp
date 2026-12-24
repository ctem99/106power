/*
 * PowerNVE1000e: Intel's gigabit card 82574L (QEMU's "e1000e") for the 64-bit PowerPC kernel. Apple's driver for it is closed and exists for
 * Intel alone. The order of the steps that bring the card up follows OpenBSD's em(4), sys/dev/pci/if_em.c and if_em_hw.c of
 * OpenBSD 6.9, and e1000ereg.h has the registers' names from there (the licence is there).
 *
 * Why this card. QEMU has no model of the BCM5719, and no driver can serve both: they share neither registers nor rings. This one is the
 * nearest it does well: PCI Express, interrupts by message, addresses of 64 bits, checksums made by the card. So what a driver for the
 * other needs around itself is here already: the family, the message's way (PowerNVPCI, PowerNVXICS), the packets' memory and its addresses.
 *
 * The packets. They go to and from the card where they lie, at their real addresses of 64 bits with the bit that leaves the
 * bridge's table out (PowerNVDMA). A ring of 256 descriptors for each way. The card makes and checks the sums of IPv4, TCP and
 * UDP. Everything but the interrupt itself runs on the driver's work loop; the interrupt takes the causes from the card, which
 * then asks no more until the work loop has done them all.
 *
 * Not here: cutting large TCP segments up in the card, more than one ring, frames above 1518 bytes, VLAN tags in the card, a
 * speed set by hand, wake on LAN, sleep, a watch over a card that stops sending.
 */
#include "PowerNVE1000e.h"
#include "e1000ereg.h"

#include <IOKit/IOLib.h>
#include <IOKit/network/IONetworkMedium.h>
extern "C" {
#include <sys/kpi_mbuf.h>
}

#define NAME "PowerNVE1000e: "

#define super IOEthernetController
OSDefineMetaClassAndStructors(org_106power_PowerNVE1000e, IOEthernetController)

#define CAUSES (E1000_ICR_TXDW | E1000_ICR_LSC | E1000_ICR_RXDMT0 | E1000_ICR_RXO | E1000_ICR_RXT0)

/* times: of 1.024 microseconds for the delays, of 256 nanoseconds between two interrupts (8000 a second at most) */
#define DELAY		64
#define BETWEEN		(1000000000 / (8000 * 256))

#define ETHERNET_HEADER	14
#define IP_SUM		10		/* the sum's place in the header */
#define TCP_SUM		16
#define UDP_SUM		6

/* what is stored before is seen before what follows, by the card too; what is loaded before is older than what follows */
static inline void sync(void)
{
    __asm__ volatile("sync" : : : "memory");
}

/* ---- the card ---------------------------------------------------------------------------------------------------------- */

/* no interrupts, no access to memory */
void org_106power_PowerNVE1000e::quiet(void)
{
    set(E1000_IMC, 0xffffffff);
    set(E1000_RCTL, 0);
    set(E1000_TCTL, E1000_TCTL_PSP);
    get(E1000_STATUS);
}

bool org_106power_PowerNVE1000e::reset(void)
{
    int i;

    set(E1000_CTRL, get(E1000_CTRL) | E1000_CTRL_GIO_MASTER_DISABLE);
    for (i = 0; i < 100 && (get(E1000_STATUS) & E1000_STATUS_GIO_MASTER_ENABLE); i++)
        IODelay(100);
    quiet();
    IOSleep(10);

    /* the card's own firmware must not be at the PHY meanwhile */
    for (i = 0; i < 10; i++) {
        set(E1000_EXTCNF_CTRL, get(E1000_EXTCNF_CTRL) | E1000_EXTCNF_CTRL_MDIO_SW_OWNERSHIP);
        if (get(E1000_EXTCNF_CTRL) & E1000_EXTCNF_CTRL_MDIO_SW_OWNERSHIP)
            break;
        IOSleep(2);
    }
    set(E1000_CTRL, get(E1000_CTRL) | E1000_CTRL_RST);
    IOSleep(20);
    for (i = 0; !(get(E1000_EECD) & E1000_EECD_AUTO_RD); i++) {
        if (i == 100)
            return false;
        IOSleep(1);
    }
    set(E1000_EXTCNF_CTRL, get(E1000_EXTCNF_CTRL) & ~E1000_EXTCNF_CTRL_MDIO_SW_OWNERSHIP);
    set(E1000_IMC, 0xffffffff);
    get(E1000_ICR);
    return get(E1000_STATUS) != 0xffffffff;
}

/* after a reset: the rings and what is to be done with packets, then the card runs */
void org_106power_PowerNVE1000e::go(void)
{
    int i;

    /* bits without a name in if_em_hw.c, which sets them so for this card */
    set(E1000_CTRL_EXT, (get(E1000_CTRL_EXT) & ~0x00800000) | 0x00400000);
    set(E1000_CTRL, (get(E1000_CTRL) & ~(0x20000000 | E1000_CTRL_FRCSPD | E1000_CTRL_FRCDPX)) | E1000_CTRL_SLU);
    set(E1000_GCR, get(E1000_GCR) | E1000_GCR_L1_ACT_WITHOUT_L0S_RX);
    setAddress();
    for (i = 0; i < 128; i++)
        set(E1000_MTA + 4 * i, 0);

    set(E1000_TDLEN, PIECES * sizeof(Descriptor));
    set(E1000_TDBAH, (UInt32)(sending.address >> 32));
    set(E1000_TDBAL, (UInt32)sending.address);
    set(E1000_TDT, 0);
    set(E1000_TDH, 0);
    set(E1000_TIPG, 8 | 8 << 10 | 6 << 20);
    set(E1000_TIDV, DELAY);
    set(E1000_TADV, DELAY);
    set(E1000_TXDCTL, (get(E1000_TXDCTL) & ~E1000_TXDCTL_WTHRESH) | E1000_TXDCTL_FULL_TX_DESC_WB);
    set(E1000_TCTL, E1000_TCTL_PSP | E1000_TCTL_EN | E1000_TCTL_MULR | E1000_COLLISION_THRESHOLD << E1000_CT_SHIFT |
        E1000_COLLISION_DISTANCE << E1000_COLD_SHIFT);

    set(E1000_RDTR, 0);
    set(E1000_RADV, DELAY);
    set(E1000_ITR, BETWEEN);
    set(E1000_RXCSUM, get(E1000_RXCSUM) | E1000_RXCSUM_IPOFL | E1000_RXCSUM_TUOFL);
    set(E1000_RDLEN, PIECES * sizeof(Descriptor));
    set(E1000_RDBAH, (UInt32)(receiving.address >> 32));
    set(E1000_RDBAL, (UInt32)receiving.address);
    set(E1000_RCTL, receiveControl);
    set(E1000_RDH, 0);
    sync();
    set(E1000_RDT, PIECES - 1);
}

void org_106power_PowerNVE1000e::setAddress(void)
{
    const UInt8 *b = address.bytes;

    set(E1000_RA, b[0] | b[1] << 8 | b[2] << 16 | (UInt32)b[3] << 24);
    set(E1000_RA + 4, b[4] | b[5] << 8 | E1000_RAH_AV);
}

/* ---- the rings --------------------------------------------------------------------------------------------------------- */

bool org_106power_PowerNVE1000e::makeRing(Ring *ring)
{
    IOByteCount length, size = PIECES * sizeof(Descriptor);

    ring->memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionOutIn | kIOMemoryPhysicallyContiguous,
                                                                    size, 0x0000fffffffff000ULL);
    if (!ring->memory)
        return false;
    ring->at = (volatile Descriptor *)ring->memory->getBytesNoCopy();
    ring->address = ring->memory->getPhysicalSegment(0, &length, kIOMemoryMapperNone) | direct;
    bzero((void *)ring->at, size);
    return length >= size;
}

void org_106power_PowerNVE1000e::freeRing(Ring *ring)
{
    dropPackets(ring);
    if (ring->memory)
        ring->memory->release();
    ring->memory = 0;
}

void org_106power_PowerNVE1000e::dropPackets(Ring *ring)
{
    for (int i = 0; i < PIECES; i++) {
        if (ring->packets[i])
            freePacket(ring->packets[i]);
        ring->packets[i] = 0;
    }
}

/* the receiving ring's packet at this place to the card */
bool org_106power_PowerNVE1000e::give(UInt32 at)
{
    IOPhysicalSegment piece;

    if (receiveCursor->getPhysicalSegments(receiving.packets[at], &piece, 1) != 1)
        return false;
    receiving.at[at].address = OSSwapHostToLittleInt64(piece.location | direct);
    return true;
}

/* ---- sending ----------------------------------------------------------------------------------------------------------- */

/* tells the card where the packet's sums are, when it is not what the last one said; the descriptors that took */
UInt32 org_106power_PowerNVE1000e::putContext(mbuf_t packet, UInt32 demand)
{
    volatile Descriptor *d = &sending.at[nextToSend];
    UInt8 first = 0x45;
    UInt32 ip, wanted, sum;

    mbuf_copydata(packet, ETHERNET_HEADER, 1, &first);
    ip = (first & 15) * 4;
    wanted = ip << 8 | demand;
    if (wanted == context)
        return 0;
    context = wanted;
    sum = ETHERNET_HEADER + ip + (demand & kChecksumUDP ? UDP_SUM : TCP_SUM);
    /* start, place and end of each sum; an end of 0 is the packet's */
    d->address = OSSwapHostToLittleInt64((UInt64)(ETHERNET_HEADER + ip) << 32 | (UInt64)sum << 40 | ETHERNET_HEADER |
                                         (ETHERNET_HEADER + IP_SUM) << 8 | (ETHERNET_HEADER + ip - 1) << 16);
    d->command = OSSwapHostToLittleInt32(E1000_TXD_CMD_DEXT | E1000_TXD_CMD_IFCS | E1000_TXD_CMD_IP |
                                         (demand & kChecksumTCP ? E1000_TXD_CMD_TCP : 0));
    d->status = 0;
    nextToSend = (nextToSend + 1) % PIECES;
    return 1;
}

/* on the work loop, which the family's queue sees to */
UInt32 org_106power_PowerNVE1000e::outputPacket(mbuf_t packet, void *)
{
    IOPhysicalSegment pieces[PARTS];
    UInt32 count, i, demand, options = 0, command, at = 0;

    if (!running) {
        freePacket(packet);
        return kIOReturnOutputDropped;
    }
    if (PIECES - unsent < ROOM)
        sent();
    if (PIECES - unsent < ROOM) {
        stalled = true;
        return kIOReturnOutputStall;
    }
    if (!(count = sendCursor->getPhysicalSegmentsWithCoalesce(packet, pieces, PARTS))) {
        stats->outputErrors++;
        freePacket(packet);
        return kIOReturnOutputDropped;
    }
    getChecksumDemand(packet, kChecksumFamilyTCPIP, &demand);
    demand &= kChecksumIP | kChecksumTCP | kChecksumUDP;
    if (demand) {
        unsent += putContext(packet, demand);
        options = (demand & kChecksumIP ? E1000_TXD_POPTS_IXSM << 8 : 0) |
                  (demand & (kChecksumTCP | kChecksumUDP) ? E1000_TXD_POPTS_TXSM << 8 : 0);
    }
    for (i = 0; i < count; i++) {
        at = nextToSend;
        command = E1000_TXD_CMD_DEXT | E1000_TXD_DTYP_D | E1000_TXD_CMD_IFCS | E1000_TXD_CMD_IDE | (UInt32)pieces[i].length;
        if (i == count - 1)
            command |= E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS;
        sending.at[at].address = OSSwapHostToLittleInt64(pieces[i].location | direct);
        sending.at[at].command = OSSwapHostToLittleInt32(command);
        sending.at[at].status = OSSwapHostToLittleInt32(options);
        nextToSend = (at + 1) % PIECES;
    }
    unsent += count;
    sending.packets[at] = packet;
    stats->outputPackets++;
    sync();
    set(E1000_TDT, nextToSend);
    return kIOReturnOutputSuccess;
}

/* frees what the card has sent */
void org_106power_PowerNVE1000e::sent(void)
{
    UInt32 last, taken;

    while (unsent) {
        for (last = nextSent, taken = 1; !sending.packets[last]; last = (last + 1) % PIECES)
            taken++;
        if (!(OSSwapLittleToHostInt32(sending.at[last].status) & E1000_TXD_STAT_DD))
            break;
        freePacket(sending.packets[last], kDelayFree);
        sending.packets[last] = 0;
        unsent -= taken;
        nextSent = (last + 1) % PIECES;
    }
    releaseFreePackets();
}

/* ---- receiving --------------------------------------------------------------------------------------------------------- */

void org_106power_PowerNVE1000e::received(void)
{
    const UInt32 bad = E1000_RXD_ERR_CE | E1000_RXD_ERR_SE | E1000_RXD_ERR_SEQ | E1000_RXD_ERR_CXE | E1000_RXD_ERR_RXE;
    UInt32 at, status, errors, length, checked, good, given = PIECES;
    volatile Descriptor *d;
    mbuf_t packet, old;
    bool replaced;

    for (;;) {
        d = &receiving.at[at = nextReceived];
        status = OSSwapLittleToHostInt32(d->status);
        if (!(status & E1000_RXD_STAT_DD))
            break;
        sync();
        length = OSSwapLittleToHostInt32(d->command) & 0xffff;
        errors = status >> 8 & 0xff;
        packet = 0;
        if ((errors & bad) || !(status & E1000_RXD_STAT_EOP) || !length)
            stats->inputErrors++;
        else {
            old = receiving.packets[at];
            packet = replaceOrCopyPacket(&receiving.packets[at], length, &replaced);
            if (packet && replaced && !give(at)) {
                freePacket(receiving.packets[at]);
                receiving.packets[at] = old;
                packet = 0;
            }
            if (!packet)
                etherStats->dot3RxExtraEntry.resourceErrors++;
        }
        if (packet) {
            if (!(status & E1000_RXD_STAT_IXSM)) {
                checked = (status & E1000_RXD_STAT_IPCS ? kChecksumIP : 0) |
                          (status & E1000_RXD_STAT_TCPCS ? kChecksumTCP | kChecksumUDP : 0);
                good = checked & ~((errors & E1000_RXD_ERR_IPE ? kChecksumIP : 0) |
                                   (errors & E1000_RXD_ERR_TCPE ? kChecksumTCP | kChecksumUDP : 0));
                setChecksumResult(packet, kChecksumFamilyTCPIP, checked, good);
            }
            stats->inputPackets++;
            interface->inputPacket(packet, length, IOEthernetInterface::kInputOptionQueuePacket);
        }
        d->status = 0;
        given = at;
        nextReceived = (at + 1) % PIECES;
        if (at % 32 == 31) {
            sync();
            set(E1000_RDT, at);
        }
    }
    if (given != PIECES) {
        sync();
        set(E1000_RDT, given);
        interface->flushInputQueue();
    }
}

/* ---- interrupts -------------------------------------------------------------------------------------------------------- */

/* in the interrupt itself: reading the causes clears them. A line may be another device's too */
bool org_106power_PowerNVE1000e::interrupt(OSObject *owner, IOFilterInterruptEventSource *)
{
    org_106power_PowerNVE1000e *self = (org_106power_PowerNVE1000e *)owner;
    UInt32 now = self->get(E1000_ICR);

    if (!now || now == 0xffffffff)
        return false;
    self->set(E1000_IMC, 0xffffffff);
    OSBitOrAtomic(now, &self->causes);
    return true;
}

void org_106power_PowerNVE1000e::work(OSObject *owner, IOInterruptEventSource *, int)
{
    org_106power_PowerNVE1000e *self = (org_106power_PowerNVE1000e *)owner;
    UInt32 now = OSBitAndAtomic(0, &self->causes);

    if (!self->running)
        return;
    self->received();
    self->sent();
    if (self->stalled && PIECES - self->unsent >= ROOM) {
        self->stalled = false;
        self->queue->service();
    }
    if (now & E1000_ICR_LSC)
        self->link();
    /* what has come meanwhile stands in the causes and interrupts at once */
    self->set(E1000_IMS, CAUSES);
}

/* ---- the link ---------------------------------------------------------------------------------------------------------- */

static const struct { UInt32 type, speed, status; } media[] = {
    { kIOMediumEthernetAuto, 0, 0 },
    { kIOMediumEthernet10BaseT | kIOMediumOptionHalfDuplex, 10, E1000_STATUS_SPEED_10 },
    { kIOMediumEthernet10BaseT | kIOMediumOptionFullDuplex, 10, E1000_STATUS_SPEED_10 | E1000_STATUS_FD },
    { kIOMediumEthernet100BaseTX | kIOMediumOptionHalfDuplex, 100, E1000_STATUS_SPEED_100 },
    { kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex, 100, E1000_STATUS_SPEED_100 | E1000_STATUS_FD },
    { kIOMediumEthernet1000BaseT | kIOMediumOptionFullDuplex, 1000, E1000_STATUS_SPEED_1000 | E1000_STATUS_FD },
};
#define MEDIA (sizeof(media) / sizeof(media[0]))

bool org_106power_PowerNVE1000e::publishMedia(void)
{
    OSDictionary *all = OSDictionary::withCapacity(MEDIA);
    bool ok = all != 0;

    for (UInt32 i = 0; ok && i < MEDIA; i++) {
        IONetworkMedium *medium = IONetworkMedium::medium(media[i].type, (UInt64)media[i].speed * 1000000);

        ok = medium && IONetworkMedium::addMedium(all, medium);
        if (medium)
            medium->release();
    }
    ok = ok && publishMediumDictionary(all) && setCurrentMedium(IONetworkMedium::getMediumWithType(all, kIOMediumEthernetAuto));
    if (all)
        all->release();
    return ok;
}

void org_106power_PowerNVE1000e::link(void)
{
    UInt32 status = get(E1000_STATUS), i;

    if (!(status & E1000_STATUS_LU)) {
        setLinkStatus(kIONetworkLinkValid);
        IOLog(NAME "link down\n");
        return;
    }
    for (i = 1; i < MEDIA - 1 && media[i].status != (status & (E1000_STATUS_SPEED_MASK | E1000_STATUS_FD)); i++)
        ;
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive,
                  IONetworkMedium::getMediumWithType(getMediumDictionary(), media[i].type), (UInt64)media[i].speed * 1000000);
    IOLog(NAME "link up, %u Mbit/s, %s duplex\n", (unsigned)media[i].speed, status & E1000_STATUS_FD ? "full" : "half");
}

IOReturn org_106power_PowerNVE1000e::selectMedium(const IONetworkMedium *medium)
{
    if (!medium || medium->getType() != kIOMediumEthernetAuto)
        return kIOReturnUnsupported;
    setCurrentMedium(medium);
    return kIOReturnSuccess;
}

/* ---- the family's calls ------------------------------------------------------------------------------------------------ */

bool org_106power_PowerNVE1000e::createWorkLoop(void)
{
    workLoop = IOWorkLoop::workLoop();
    return workLoop != 0;
}

IOWorkLoop *org_106power_PowerNVE1000e::getWorkLoop(void) const
{
    return workLoop;
}

IOOutputQueue *org_106power_PowerNVE1000e::createOutputQueue(void)
{
    return IOGatedOutputQueue::withTarget(this, workLoop);
}

bool org_106power_PowerNVE1000e::start(IOService *provider)
{
    IOMapper *mapper;
    addr64_t mask = 0;
    int type, index, i;
    UInt32 low, high;

    if (!super::start(provider) || !(card = OSDynamicCast(IOPCIDevice, provider)))
        return false;
    card->retain();
    card->setMemoryEnable(true);
    card->setBusMasterEnable(true);
    if ((mapper = IOMapper::copyMapperForDevice(card))) {
        if (!mapper->getBypassMask(&mask))
            mask = 0;
        mapper->release();
    }
    direct = mask;
    if (!direct || !(map = card->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0))) {
        IOLog(NAME "%s: no %s\n", card->getName(), direct ? "registers" : "way to the memory past the bridge's table");
        return false;
    }
    registers = (volatile UInt8 *)map->getVirtualAddress();
    if (!reset()) {
        IOLog(NAME "%s: the card does not come out of its reset\n", card->getName());
        return false;
    }
    low = get(E1000_RA);
    high = get(E1000_RA + 4);
    for (i = 0; i < 6; i++)
        address.bytes[i] = (UInt8)(i < 4 ? low >> 8 * i : high >> 8 * (i - 4));
    if (!(high & E1000_RAH_AV) || (address.bytes[0] & 1)) {
        IOLog(NAME "%s: the card has no address of its own\n", card->getName());
        return false;
    }
    receiveControl = E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_SZ_2048 | E1000_RCTL_SECRC;

    sendCursor = IOMbufNaturalMemoryCursor::withSpecification(PAGE_SIZE, PARTS);
    receiveCursor = IOMbufNaturalMemoryCursor::withSpecification(PAGE_SIZE, 1);
    if (!sendCursor || !receiveCursor || !makeRing(&sending) || !makeRing(&receiving)) {
        IOLog(NAME "%s: no memory\n", card->getName());
        return false;
    }

    /* a message where the card has one, else the line, which is interrupt 0 */
    for (index = 0; card->getInterruptType(index, &type) == kIOReturnSuccess && !(type & kIOInterruptTypePCIMessaged); index++)
        ;
    if (card->getInterruptType(index, &type) != kIOReturnSuccess)
        index = type = 0;
    source = IOFilterInterruptEventSource::filterInterruptEventSource(this, work, interrupt, card, index);
    if (!source || workLoop->addEventSource(source) != kIOReturnSuccess) {
        IOLog(NAME "%s: no interrupt\n", card->getName());
        return false;
    }
    source->enable();
    setProperty("InterruptsByMessage", (type & kIOInterruptTypePCIMessaged) != 0);
    IOLog(NAME "%s: %02x:%02x:%02x:%02x:%02x:%02x, interrupts by %s\n", card->getName(), address.bytes[0], address.bytes[1],
          address.bytes[2], address.bytes[3], address.bytes[4], address.bytes[5],
          type & kIOInterruptTypePCIMessaged ? "message" : "the line");

    if (!publishMedia() || !attachInterface((IONetworkInterface **)&interface, false))
        return false;
    interface->registerService();
    return true;
}

void org_106power_PowerNVE1000e::stop(IOService *provider)
{
    if (interface)
        detachInterface(interface, true);
    if (source)
        source->disable();
    if (registers)
        quiet();
    super::stop(provider);
}

/* the card must not write to the memory of what comes next */
void org_106power_PowerNVE1000e::systemWillShutdown(IOOptionBits specifier)
{
    if (registers)
        quiet();
    super::systemWillShutdown(specifier);
}

void org_106power_PowerNVE1000e::free(void)
{
    if (source) {
        workLoop->removeEventSource(source);
        source->release();
    }
    if (interface)
        interface->release();
    freeRing(&sending);
    freeRing(&receiving);
    if (sendCursor)
        sendCursor->release();
    if (receiveCursor)
        receiveCursor->release();
    if (map)
        map->release();
    if (card)
        card->release();
    if (workLoop)
        workLoop->release();
    super::free();
}

bool org_106power_PowerNVE1000e::configureInterface(IONetworkInterface *netif)
{
    IONetworkData *data;

    if (!super::configureInterface(netif))
        return false;
    data = netif->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer()))
        return false;
    data = netif->getParameter(kIOEthernetStatsKey);
    return data && (etherStats = (IOEthernetStats *)data->getBuffer());
}

/* the interface goes up; on the work loop */
IOReturn org_106power_PowerNVE1000e::enable(IONetworkInterface *)
{
    UInt32 i;

    if (running)
        return kIOReturnSuccess;
    if (!reset())
        return kIOReturnIOError;
    bzero((void *)sending.at, PIECES * sizeof(Descriptor));
    bzero((void *)receiving.at, PIECES * sizeof(Descriptor));
    nextToSend = nextSent = unsent = context = nextReceived = 0;
    stalled = false;
    for (i = 0; i < PIECES; i++) {
        if (!(receiving.packets[i] = allocatePacket(kIOEthernetMaxPacketSize)) || !give(i)) {
            dropPackets(&receiving);
            return kIOReturnNoMemory;
        }
    }
    causes = 0;
    running = true;
    go();
    queue = getOutputQueue();
    queue->setCapacity(1024);
    queue->start();
    link();
    set(E1000_IMS, CAUSES);
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVE1000e::disable(IONetworkInterface *)
{
    if (!running)
        return kIOReturnSuccess;
    queue->stop();
    queue->flush();
    running = false;
    reset();
    dropPackets(&sending);
    dropPackets(&receiving);
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVE1000e::getHardwareAddress(IOEthernetAddress *result)
{
    *result = address;
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVE1000e::setHardwareAddress(const IOEthernetAddress *wanted)
{
    address = *wanted;
    setAddress();
    return kIOReturnSuccess;
}

/* the list says which; none are wanted when there is no list */
IOReturn org_106power_PowerNVE1000e::setMulticastMode(bool active)
{
    if (!active)
        setMulticastList(0, 0);
    return kIOReturnSuccess;
}

/* a table of 4096 bits, one for the upper 12 bits of the address */
IOReturn org_106power_PowerNVE1000e::setMulticastList(IOEthernetAddress *list, UInt32 count)
{
    UInt32 table[128], i, bit;

    bzero(table, sizeof(table));
    for (i = 0; i < count; i++) {
        bit = list[i].bytes[4] >> 4 | list[i].bytes[5] << 4;
        table[bit >> 5] |= 1 << (bit & 31);
    }
    for (i = 0; i < 128; i++)
        set(E1000_MTA + 4 * i, table[i]);
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVE1000e::setPromiscuousMode(bool active)
{
    receiveControl &= ~(E1000_RCTL_UPE | E1000_RCTL_MPE);
    if (active)
        receiveControl |= E1000_RCTL_UPE | E1000_RCTL_MPE;
    if (running)
        set(E1000_RCTL, receiveControl);
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVE1000e::getChecksumSupport(UInt32 *mask, UInt32 family, bool)
{
    if (family != kChecksumFamilyTCPIP)
        return kIOReturnUnsupported;
    *mask = kChecksumIP | kChecksumTCP | kChecksumUDP;
    return kIOReturnSuccess;
}

UInt32 org_106power_PowerNVE1000e::getFeatures(void) const
{
    return kIONetworkFeatureMultiPages;
}

const OSString *org_106power_PowerNVE1000e::newVendorString(void) const
{
    return OSString::withCString("Intel");
}

const OSString *org_106power_PowerNVE1000e::newModelString(void) const
{
    return OSString::withCString("82574L");
}
