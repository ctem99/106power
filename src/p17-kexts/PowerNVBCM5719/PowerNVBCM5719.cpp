/*
 * PowerNVBCM5719: Broadcom's gigabit Ethernet chip BCM5719, of four ports, for the 64-bit PowerPC kernel. Each port is a PCI function
 * and gets a driver, a work loop and an interface of its own. A machine may have several of the chips; IBM's S822 has two, behind the
 * host bridges 1 and 5, and so eight interfaces. The log names a port by the firmware's number of its host bridge, which is Linux's
 * PCI domain, and its place in the chip: "bridge-1 port 3" is Linux's 0001:xx:00.3.
 *
 * The order of the steps follows OpenBSD's bge(4) and brgphy(4), sys/dev/pci/if_bge.c and sys/dev/mii/brgphy.c of OpenBSD 6.9, by
 * Bill Paul; bcm5719reg.h has the registers' names from there, and the licence. Beside it stand Broadcom's programmer's guide
 * (571X-5720-PG102, "guide" below, with its sections), and Linux's tg3.c as the description of what the chip needs beyond that: the
 * lengths of the pieces it can read, the bits against its known faults, the order of the locks.
 *
 * The packets. Two rings give the chip empty buffers, one for frames up to 1536 bytes, one for longer ones, whose buffers may lie in
 * four pieces; the second is on while the interface's MTU is above 1500. The chip gives them back, filled, in a third ring, and says
 * how far it is in both directions in a status block in memory. Packets go to and from the chip where they lie, at the addresses past
 * the bridge's table (PowerNVDMA). The chip makes the sums of IPv4 and TCP and checks those and UDP's. bge(4) says that
 * chips of this family can send a UDP sum of 0, which stands for no sum, so UDP's are made by the system.
 *
 * Interrupts. The status block has a tag that changes each time the chip writes it. The work loop gives the tag back that it has seen;
 * when that is not the last one the chip interrupts again, so nothing is missed between the two. By message the chip masks itself with
 * each interrupt (guide 13.32.1); by the line the filter does it. When no interrupt comes though the block has changed, the timer finds
 * that, says so and does the work.
 *
 * The management processor (APE). Its firmware may use the same ports for the machine's service processor. It is asked for its locks
 * before a reset and before each access to the PHY, it is told when the driver takes a port and when it leaves it, and its part of the
 * MAC's mode is kept. A link that is up is taken as it is when it is the best that both ends can do (phyStart); else the PHY is set
 * anew. A port that is switched off keeps its link.
 *
 * Not here: cutting large TCP segments up in the chip, more than one ring each way (PowerNVPCI gives a device one message, and one ring
 * needs no more), VLAN tags in the chip, a speed set by hand, fibre ports, wake on LAN, sleep.
 */
#include "PowerNVBCM5719.h"
#include "bcm5719reg.h"

#include <IOKit/IOLib.h>
#include <IOKit/network/IONetworkMedium.h>
extern "C" {
#include <sys/kpi_mbuf.h>
}

#define NAME "PowerNVBCM5719: "
#define LOG(format, ...) do { \
        bool mine = beginLine(); \
        IOLog(NAME "bridge-%u port %u: " format "\n", (unsigned)bridge, (unsigned)function, ## __VA_ARGS__); \
        endLine(mine); \
    } while (0)

/* four ports speak at once: a line of one is not cut by another's */
static volatile UInt32 speaking;

static bool beginLine(void)
{
    for (int i = 0; i < 1000; i++) {
        if (OSCompareAndSwap(0, 1, &speaking))
            return true;
        IODelay(10);
    }
    return false;
}

static void endLine(bool mine)
{
    if (mine)
        OSCompareAndSwap(1, 0, &speaking);
}

#define super IOEthernetController
OSDefineMetaClassAndStructors(org_106power_PowerNVBCM5719, IOEthernetController)

/* the way to the chip's memory: BAR 0's second half, whose place in it stays 0 */
#define MEMORY			0x8000

/* for the status block: microseconds after a frame, or so many frames, whichever is first */
#define RECEIVE_TICKS		72		/* guide 7.1, step 35 */
#define RECEIVE_FRAMES		32
#define SEND_TICKS		150
#define SEND_FRAMES		64
#define FRAMES_MEANWHILE	5		/* guide 7.1, step 37: while the driver works */

#define TICK			1000		/* ms between two looks of the timer */
#define STUCK			5		/* ticks without a frame sent, then the port is started anew */

#define SWAPS			(BGE_MODECTL_WORDSWAP_NONFRAME | BGE_MODECTL_BYTESWAP_NONFRAME | BGE_MODECTL_BYTESWAP_DATA | \
				 BGE_MODECTL_WORDSWAP_DATA)
#define MISC_CONTROL		(BGE_PCIMISCCTL_INDIRECT_ACCESS | BGE_PCIMISCCTL_ENDIAN_WORDSWAP | BGE_PCIMISCCTL_PCISTATE_RW | \
				 BGE_PCIMISCCTL_TAGGED_STATUS)
#define APE_ALLOWED		(BGE_PCISTATE_ALLOW_APE_CTLSPC_WR | BGE_PCISTATE_ALLOW_APE_SHMEM_WR | BGE_PCISTATE_ALLOW_APE_PSPACE_WR)
#define APE_FRAMES		(BGE_MACMODE_APE_RX_EN | BGE_MACMODE_APE_TX_EN)
#define LINK_EVENTS		(BGE_MACSTAT_SYNC_CHANGED | BGE_MACSTAT_CFG_CHANGED | BGE_MACSTAT_MI_COMPLETE | BGE_MACSTAT_LINK_CHANGED)

/* registers of the PHY that every PHY has: IEEE 802.3 clause 22 */
#define PHY_CONTROL		0
#define   PHY_RESET		  0x8000
#define   PHY_NEGOTIATE		  0x1000
#define   PHY_OFF		  0x0800
#define   PHY_ISOLATED		  0x0400
#define   PHY_NEGOTIATE_NOW	  0x0200
#define PHY_STATUS		1
#define   PHY_LINK		  0x0004
#define PHY_ID1			2
#define PHY_ID2			3
#define PHY_OFFER		4
#define PHY_PARTNER		5
#define   OFFER_ALL		  0x01e1	/* 10 and 100 Mbit/s, half and full duplex */
#define   OFFER_PAUSE		  0x0400
#define   OFFER_PAUSE_ONE_WAY	  0x0800
#define PHY_OFFER_1000		9
#define   OFFER_1000_FULL	  0x0200
#define PHY_PARTNER_1000	10

/* a buffer's cookie comes back with the frame in it */
#define COOKIE			0x5a000000
#define COOKIE_JUMBO		0x00010000

/* what is stored before is seen before what follows, by the chip too; what is loaded before is older than what follows */
static inline void sync(void)
{
    __asm__ volatile("sync" : : : "memory");
}

/* tg3.c tg3_4g_overflow_test: a piece, with the 8 bytes behind it, must not pass a boundary of 4 GiB */
static inline bool crosses(UInt64 at, UInt32 length)
{
    return (UInt32)((UInt32)at + length + 8) < (UInt32)at;
}

void org_106power_PowerNVBCM5719::refuse(const char *why)
{
    IOLog(NAME "%s: refused: %s\n", card->getName(), why);
}

void org_106power_PowerNVBCM5719::say(const char *what)
{
    LOG("%s", what);
}

/* the chip's memory below 32 KiB, which has the boot code's words and the control blocks of the rings */
UInt32 org_106power_PowerNVBCM5719::memoryGet(UInt32 at) const
{
    return get(MEMORY + at);
}

void org_106power_PowerNVBCM5719::memorySet(UInt32 at, UInt32 value)
{
    put(MEMORY + at, value);
}

/* ---- the management processor ------------------------------------------------------------------------------------------- */

/* the bit by which this port's driver asks for a lock and has it: if_bge.c bge_ape_lock */
UInt32 org_106power_PowerNVBCM5719::apeBit(UInt32 lock) const
{
    return lock == apePhyLock() || !function ? BGE_APE_LOCK_REQ_DRIVER0 : 1 << function;
}

UInt32 org_106power_PowerNVBCM5719::apePhyLock(void) const
{
    static const UInt8 locks[4] = { BGE_APE_LOCK_PHY0, BGE_APE_LOCK_PHY1, BGE_APE_LOCK_PHY2, BGE_APE_LOCK_PHY3 };

    return locks[function];
}

/* the lock for a reset is kept by another port for as long as its own takes, and the four start together */
bool org_106power_PowerNVBCM5719::apeLock(UInt32 lock)
{
    UInt32 bit = apeBit(lock);
    bool patient = lock == BGE_APE_LOCK_GRC;

    if (!managed)
        return true;
    apeSet(BGE_APE_PER_LOCK_REQ + 4 * lock, bit);
    for (int i = 0; i < (patient ? 10000 : 2000); i++) {
        if (apeGet(BGE_APE_PER_LOCK_GRANT + 4 * lock) == bit)
            return true;
        if (patient)
            IOSleep(1);
        else
            IODelay(10);
    }
    if (!apeDeaf)
        LOG("the management processor keeps lock %u, owner 0x%x", (unsigned)lock, (unsigned)apeGet(BGE_APE_PER_LOCK_GRANT + 4 * lock));
    apeDeaf = true;
    apeSet(BGE_APE_PER_LOCK_GRANT + 4 * lock, bit);      /* takes the request back */
    return false;
}

void org_106power_PowerNVBCM5719::apeUnlock(UInt32 lock)
{
    if (managed)
        apeSet(BGE_APE_PER_LOCK_GRANT + 4 * lock, apeBit(lock));
}

/* the driver takes the port or leaves it: if_bge.c bge_ape_driver_state_change, bge_ape_send_event */
void org_106power_PowerNVBCM5719::apeTell(Kind kind)
{
    UInt32 event = BGE_APE_EVENT_STATUS_DRIVER_EVNT | BGE_APE_EVENT_STATUS_STATE_CHNGE | BGE_APE_EVENT_STATUS_EVENT_PENDING;
    bool first;

    if (!managed)
        return;
    if (kind == STARTING) {
        first = apeGet(BGE_APE_HOST_SEG_SIG) != BGE_APE_HOST_SEG_SIG_MAGIC;
        apeSet(BGE_APE_HOST_INIT_COUNT, first ? 0 : apeGet(BGE_APE_HOST_INIT_COUNT) + 1);
        apeSet(BGE_APE_HOST_SEG_SIG, BGE_APE_HOST_SEG_SIG_MAGIC);
        apeSet(BGE_APE_HOST_SEG_LEN, BGE_APE_HOST_SEG_LEN_MAGIC);
        apeSet(BGE_APE_HOST_DRIVER_ID, BGE_APE_HOST_DRIVER_ID_MAGIC(1, 0));
        apeSet(BGE_APE_HOST_BEHAVIOR, BGE_APE_HOST_BEHAV_NO_PHYLOCK);
        /* Linux's driver, which petitboot may have run, promises a sign of life every 5 s; this one promises none */
        apeSet(BGE_APE_HOST_HEARTBEAT_INT_MS, BGE_APE_HOST_HEARTBEAT_INT_DISABLE);
        apeSet(BGE_APE_HOST_DRVR_STATE, BGE_APE_HOST_DRVR_STATE_START);
        event |= BGE_APE_EVENT_STATUS_STATE_START;
    } else {
        apeSet(BGE_APE_HOST_SEG_SIG, BGE_APE_HOST_SEG_SIG_MAGIC);
        apeSet(BGE_APE_HOST_DRVR_STATE, BGE_APE_HOST_DRVR_STATE_UNLOAD);
        event |= BGE_APE_EVENT_STATUS_STATE_UNLOAD;
    }
    for (int i = 0; i < 200; i++) {
        if (!apeLock(BGE_APE_LOCK_MEM))
            return;
        if (!(apeGet(BGE_APE_EVENT_STATUS) & BGE_APE_EVENT_STATUS_EVENT_PENDING)) {
            apeSet(BGE_APE_EVENT_STATUS, event);
            apeUnlock(BGE_APE_LOCK_MEM);
            apeSet(BGE_APE_EVENT, BGE_APE_EVENT_1);
            return;
        }
        apeUnlock(BGE_APE_LOCK_MEM);
        IODelay(100);
    }
    say("the management processor does not take the driver's word");
}

/* gives back the locks a driver before this one may have left, those of this port alone: the others' drivers may be at work */
void org_106power_PowerNVBCM5719::apeStart(void)
{
    const UInt32 locks[] = { apePhyLock(), BGE_APE_LOCK_GRC, BGE_APE_LOCK_MEM, BGE_APE_LOCK_GPIO };
    UInt32 version, features;

    for (UInt32 i = 0; i < sizeof(locks) / sizeof(locks[0]); i++)
        apeSet(BGE_APE_PER_LOCK_GRANT + 4 * locks[i], apeBit(locks[i]));
    if (apeGet(BGE_APE_SEG_SIG) != BGE_APE_SEG_SIG_MAGIC) {
        say("no management firmware");
        return;
    }
    if (!(apeGet(BGE_APE_FW_STATUS) & BGE_APE_FW_STATUS_READY)) {
        LOG("management firmware is there and not ready, status 0x%08x: taken for none", (unsigned)apeGet(BGE_APE_FW_STATUS));
        return;
    }
    managed = true;
    version = apeGet(BGE_APE_FW_VERSION);
    features = apeGet(BGE_APE_FW_FEATURES);
    LOG("management firmware %s %u.%u.%u.%u", features & BGE_APE_FW_FEATURE_NCSI ? "NC-SI" :
        features & BGE_APE_FW_FEATURE_DASH ? "DASH" : "of an unknown kind", (unsigned)(version >> 24), (unsigned)(version >> 16 & 255),
        (unsigned)(version >> 8 & 255), (unsigned)(version & 255));
}

/* ---- the PHY ------------------------------------------------------------------------------------------------------------ */

bool org_106power_PowerNVBCM5719::phyAccess(UInt32 word, UInt16 *value)
{
    UInt32 answer = BGE_MICOMM_BUSY;

    if (!apeLock(apePhyLock()))
        return false;
    put(BGE_MI_COMM, word | BGE_MICOMM_BUSY | BGE_MIPHY(phy));
    for (int i = 0; i < 500 && (answer & BGE_MICOMM_BUSY); i++) {
        IODelay(10);
        answer = get(BGE_MI_COMM);
    }
    if (!(answer & BGE_MICOMM_BUSY)) {
        IODelay(5);
        answer = get(BGE_MI_COMM);
    }
    apeUnlock(apePhyLock());
    if (answer & (BGE_MICOMM_BUSY | BGE_MICOMM_READFAIL)) {
        if (!silent)
            LOG("the PHY at %u does not answer", (unsigned)phy);
        silent = true;
        return false;
    }
    if (value)
        *value = (UInt16)(answer & BGE_MICOMM_DATA);
    return true;
}

UInt16 org_106power_PowerNVBCM5719::phyGet(UInt32 at)
{
    UInt16 value = 0;

    phyAccess(BGE_MICMD_READ | BGE_MIREG(at), &value);
    return value;
}

void org_106power_PowerNVBCM5719::phySet(UInt32 at, UInt16 value)
{
    phyAccess(BGE_MICMD_WRITE | BGE_MIREG(at) | value, 0);
}

/* one of the registers behind BRGPHY_MII_AUXCTL */
UInt16 org_106power_PowerNVBCM5719::phyShadow(UInt32 which)
{
    phySet(BRGPHY_MII_AUXCTL, (UInt16)(BRGPHY_AUXCTL_SHADOW_MISC | which << BRGPHY_AUXCTL_MISC_READ_SHIFT));
    return phyGet(BRGPHY_MII_AUXCTL) & BRGPHY_AUXCTL_MISC_DATA_MASK;
}

/* a register of clause 45, by way of registers 13 and 14: tg3.c tg3_phy_cl45_write */
void org_106power_PowerNVBCM5719::phyExtended(UInt32 device, UInt32 at, UInt16 value)
{
    phySet(13, (UInt16)device);
    phySet(14, (UInt16)at);
    phySet(13, (UInt16)(0x4000 | device));
    phySet(14, value);
}

/*
 * A link that is there stays, whoever has made it: the service processor may be using it. But it has to be the best that both ends
 * can do, and Linux's driver leaves less when it closes a port that may wake the machine: it offers 10 and 100 Mbit/s alone
 * (tg3.c tg3_power_down_prepare, tg3_phy_copper_begin). What the partner can do beyond that is not in its registers then, since it
 * tells of 1000 Mbit/s only when that is offered to it (IEEE 802.3, 40.5.1). So a link stays when it has 1000 Mbit/s with full duplex,
 * or when this end has offered everything it can do.
 */
void org_106power_PowerNVBCM5719::phyStart(void)
{
    UInt16 control = phyGet(PHY_CONTROL), offer = phyGet(PHY_OFFER), offer1000 = phyGet(PHY_OFFER_1000);
    bool up, best;

    phyGet(PHY_STATUS);                         /* the first reading tells of the past */
    up = (phyGet(PHY_STATUS) & PHY_LINK) && (control & PHY_NEGOTIATE) && !(control & (PHY_OFF | PHY_ISOLATED));
    best = up && ((phyGet(BRGPHY_MII_AUXSTS) & BRGPHY_AUXSTS_AN_RES) == BRGPHY_RES_1000FD ||
                  ((offer & OFFER_ALL) == OFFER_ALL && (offer1000 & OFFER_1000_FULL)));
    LOG("PHY %04x:%04x at %u, control 0x%04x, offers 0x%04x 0x%04x, the partner 0x%04x 0x%04x: %s", phyGet(PHY_ID1), phyGet(PHY_ID2),
        (unsigned)phy, control, offer, offer1000, phyGet(PHY_PARTNER), phyGet(PHY_PARTNER_1000),
        best ? "its link is up and is kept" : up ? "its link is up, but not all was offered: negotiated anew" : "a link is negotiated");
    phySet(BRGPHY_MII_AUXCTL, 2);               /* tg3.c tg3_setup_copper_phy: out of the low power Linux leaves it in */
    if (control & (PHY_OFF | PHY_ISOLATED)) {
        phySet(PHY_CONTROL, PHY_RESET);
        for (int i = 0; i < 100 && (phyGet(PHY_CONTROL) & PHY_RESET); i++)
            IOSleep(1);
        phySet(BRGPHY_MII_AUXCTL, 2);
    }
    /* tg3.c tg3_phy_reset: frames above 1518 bytes; the lamps on again; a lower speed on a bad cable */
    phySet(BRGPHY_MII_AUXCTL, phyShadow(0) | BRGPHY_AUXCTL_LONG_PKT);
    phySet(BRGPHY_MII_PHY_EXTCTL, (phyGet(BRGPHY_MII_PHY_EXTCTL) & ~BRGPHY_PHY_EXTCTL_LED_OFF) | BRGPHY_PHY_EXTCTL_HIGH_LA);
    phySet(BRGPHY_MII_AUXCTL, phyShadow(BRGPHY_AUXCTL_SHADOW_MISC) | BRGPHY_AUXCTL_MISC_WRITE_EN | BRGPHY_AUXCTL_MISC_WIRESPEED_EN |
           BRGPHY_AUXCTL_SHADOW_MISC);
    if (best)
        return;
    phyExtended(7, 60, 0);                      /* no Energy Efficient Ethernet: device 7, register 60 is its offer */
    phySet(PHY_OFFER, OFFER_ALL | OFFER_PAUSE);
    phySet(PHY_OFFER_1000, OFFER_1000_FULL);
    phySet(PHY_CONTROL, PHY_NEGOTIATE | PHY_NEGOTIATE_NOW);
    for (int i = 0; up && i < 100 && (phyGet(PHY_STATUS) & PHY_LINK); i++)
        IOSleep(1);                             /* the old link is gone before anyone looks for the new one */
}

static const struct { UInt32 type, speed, status; } media[] = {
    { kIOMediumEthernetAuto, 0, 0 },
    { kIOMediumEthernet10BaseT | kIOMediumOptionHalfDuplex, 10, BRGPHY_RES_10HD },
    { kIOMediumEthernet10BaseT | kIOMediumOptionFullDuplex, 10, BRGPHY_RES_10FD },
    { kIOMediumEthernet100BaseTX | kIOMediumOptionHalfDuplex, 100, BRGPHY_RES_100HD },
    { kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex, 100, BRGPHY_RES_100FD },
    { kIOMediumEthernet1000BaseT | kIOMediumOptionHalfDuplex, 1000, BRGPHY_RES_1000HD },
    { kIOMediumEthernet1000BaseT | kIOMediumOptionFullDuplex, 1000, BRGPHY_RES_1000FD },
};
#define MEDIA (sizeof(media) / sizeof(media[0]))

bool org_106power_PowerNVBCM5719::publishMedia(void)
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

/* the PHY's link has changed, or it is time to look: the MAC follows what the PHY has negotiated */
void org_106power_PowerNVBCM5719::link(void)
{
    UInt32 mode, status = 0, i, send, receive;
    UInt16 both;
    bool up, full, pause;

    set(BGE_MAC_STS, LINK_EVENTS);
    phyGet(PHY_STATUS);
    up = (phyGet(PHY_STATUS) & PHY_LINK) != 0;
    for (i = 0; up && i < 100 && !(status = phyGet(BRGPHY_MII_AUXSTS) & BRGPHY_AUXSTS_AN_RES); i++)
        IODelay(10);
    if (!status)
        up = false;                             /* not yet done: the timer looks again */
    if (up == linked && (!up || !running))
        return;

    mode = get(BGE_MAC_MODE) & ~(BGE_MACMODE_PORTMODE | BGE_MACMODE_HALF_DUPLEX);
    if (!up) {
        put(BGE_MAC_MODE, mode | BGE_PORTMODE_GMII);
        linked = false;
        setLinkStatus(kIONetworkLinkValid);
        say("link down");
        return;
    }
    for (i = 1; i < MEDIA - 1 && media[i].status != status; i++)
        ;
    full = (media[i].type & kIOMediumOptionFullDuplex) != 0;
    both = phyGet(PHY_OFFER) & phyGet(PHY_PARTNER);
    pause = full && (both & OFFER_PAUSE);
    mode |= (media[i].speed == 1000 ? BGE_PORTMODE_GMII : BGE_PORTMODE_MII) | (full ? 0 : BGE_MACMODE_HALF_DUPLEX);
    if (linked && mode == get(BGE_MAC_MODE))
        return;
    put(BGE_MAC_MODE, mode);
    IODelay(40);
    send = get(BGE_TX_MODE) & ~BGE_TXMODE_FLOWCTL_ENABLE;
    receive = get(BGE_RX_MODE) & ~BGE_RXMODE_FLOWCTL_ENABLE;
    put(BGE_TX_MODE, send | (pause ? BGE_TXMODE_FLOWCTL_ENABLE : 0));
    put(BGE_RX_MODE, receive | (pause ? BGE_RXMODE_FLOWCTL_ENABLE : 0));
    linked = true;
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive,
                  IONetworkMedium::getMediumWithType(getMediumDictionary(), media[i].type), (UInt64)media[i].speed * 1000000);
    LOG("link up, %u Mbit/s, %s duplex, flow control %s", (unsigned)media[i].speed, full ? "full" : "half", pause ? "on" : "off");
}

/* ---- the chip ----------------------------------------------------------------------------------------------------------- */

/* full power, and the way to its registers, which petitboot's Linux has closed. It is not bus master before its reset: whatever rings
   it still knows are another system's */
bool org_106power_PowerNVBCM5719::wake(void)
{
    UInt8 power = 0;
    UInt16 state;

    if (card->findPCICapability(kIOPCIPowerManagementCapability, &power) && power) {
        state = card->configRead16(power + 4);
        if (state & 3) {
            LOG("the chip sleeps in state D%u, now woken", state & 3);
            card->configWrite16(power + 4, state & ~0x0103);    /* D0, no wake-up event */
            IOSleep(20);
        }
    }
    card->setBusMasterEnable(false);
    card->setMemoryEnable(true);
    return (card->configRead32(kIOPCIConfigBaseAddress0) & ~15) || card->configRead32(kIOPCIConfigBaseAddress1);
}

/* the core's reset, after which the boot code in the chip's flash sets it up: if_bge.c bge_reset, tg3.c tg3_chip_reset, guide 7.2 */
bool org_106power_PowerNVBCM5719::reset(void)
{
    UInt32 kept = BGE_MACMODE_HALF_DUPLEX | BGE_MACMODE_PORTMODE | (managed ? APE_FRAMES : 0), mode, i;
    UInt16 command, messages = 0, express;

    /* first the lock that the ports share: one that waits for it must not keep the flash from the one that has it */
    if (!apeLock(BGE_APE_LOCK_GRC))
        return false;
    mode = get(BGE_MAC_MODE) & kept;
    set(BGE_NVRAM_SWARB, BGE_NVRAMSWARB_SET1);          /* the reset gives it back */
    for (i = 0; i < 8000 && !(get(BGE_NVRAM_SWARB) & BGE_NVRAMSWARB_GNT1); i++)
        IODelay(20);
    if (i == 8000)
        say("the flash is not free, the reset goes on");

    command = card->configRead16(kIOPCIConfigCommand);
    if (messageCapability)
        messages = card->configRead16(messageCapability + 2);
    card->configWrite32(BGE_PCI_MISC_CTL, MISC_CONTROL | BGE_PCIMISCCTL_MASK_PCI_INTR);
    set(BGE_FASTBOOT_PC, 0);
    set(BGE_MARB_MODE, BGE_MARBMODE_ENABLE);
    card->configWrite32(BGE_PCI_MEMWIN_BASEADDR, 0);
    memorySet(BGE_SOFTWARE_GENCOMM, BGE_MAGIC_NUMBER);  /* the boot code answers with its complement */

    put(BGE_MISC_CFG, KEEP_EXPRESS_LINK);
    /* tg3.c tg3_override_clk: the boot code is slow with the clock a missing link leaves */
    set(BGE_CPMU_CLCK_ORIDE, CPMU_CLCK_ORIDE_MAC_ORIDE_EN);
    set(BGE_MISC_CFG, BGE_MISCCFG_RESET_CORE_CLOCKS | BGE_32BITTIME_66MHZ | KEEP_EXPRESS_LINK);
    /* nothing of the chip is touched meanwhile */
    IOSleep(100);

    if (expressCapability) {
        /* no relaxed ordering, no reading past the caches, reads of 2048 bytes at most; the errors of the reset are cleared */
        express = card->configRead16(expressCapability + 8);
        card->configWrite16(expressCapability + 8, (express & ~0x7810) | 4 << 12);
        card->configWrite16(expressCapability + 10, 0x000f);
    }
    card->configWrite32(BGE_PCI_MISC_CTL, MISC_CONTROL | BGE_PCIMISCCTL_MASK_PCI_INTR);
    card->configWrite32(BGE_PCI_PCISTATE, BGE_PCISTATE_ROM_ENABLE | BGE_PCISTATE_ROM_RETRY_ENABLE | APE_ALLOWED);
    card->configWrite16(kIOPCIConfigCommand, command);
    if (messageCapability && card->configRead16(messageCapability + 2) != messages)
        card->configWrite16(messageCapability + 2, messages);
    card->configWrite32(BGE_PCI_MEMWIN_BASEADDR, 0);

    set(BGE_MARB_MODE, BGE_MARBMODE_ENABLE);
    if (get(BGE_MARB_MODE) == 0xffffffff) {
        say("the chip does not come back from its reset");
        return false;
    }
    for (i = 0; i < 2000 && memoryGet(BGE_SOFTWARE_GENCOMM) != (UInt32)~BGE_MAGIC_NUMBER; i++)
        IOSleep(1);
    if (i == 2000)
        LOG("the boot code gives no answer, its word is 0x%08x", (unsigned)memoryGet(BGE_SOFTWARE_GENCOMM));
    set(BGE_MODE_CTL, SWAPS);
    put(BGE_MAC_MODE, (get(BGE_MAC_MODE) & ~kept) | mode);
    IODelay(40);
    apeUnlock(BGE_APE_LOCK_GRC);
    set(BGE_CPMU_CLCK_ORIDE, get(BGE_CPMU_CLCK_ORIDE) & ~CPMU_CLCK_ORIDE_MAC_ORIDE_EN);
    set(BGE_MI_MODE, BGE_MIMODE_500KHZ_CONST);          /* the MAC does not poll the PHY */
    firmware = memoryGet(BGE_SOFTWARE_GENCOMM_SIG) == BGE_MAGIC_NUMBER ? memoryGet(BGE_SOFTWARE_GENCOMM_NICCFG) : 0;
    linked = false;
    sentFrames = 0;
    return true;
}

bool org_106power_PowerNVBCM5719::stopBlock(UInt32 at, UInt32 enable)
{
    set(at, get(at) & ~enable);
    for (int i = 0; i < 1000; i++) {
        if (!(get(at) & enable))
            return true;
        IODelay(100);
    }
    LOG("block 0x%04x does not stop", (unsigned)at);
    return false;
}

/* no interrupts, nothing more is read from memory or written there: guide 7.3 */
void org_106power_PowerNVBCM5719::stopChip(void)
{
    static const UInt16 blocks[] = {
        BGE_RX_MODE, BGE_RBDI_MODE, BGE_RXLP_MODE, BGE_RDBDI_MODE, BGE_RDC_MODE, BGE_RBDC_MODE,
        BGE_SRS_MODE, BGE_SBDI_MODE, BGE_SDI_MODE, BGE_RDMA_MODE, BGE_SDC_MODE, BGE_SBDC_MODE,
        BGE_TX_MODE, BGE_HCC_MODE, BGE_WDMA_MODE,
    };

    quiet();
    for (UInt32 i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++)
        stopBlock(blocks[i], 2);                /* bit 1 is the enable bit of each */
    set(BGE_FTQ_RESET, 0xffffffff);
    put(BGE_FTQ_RESET, 0);
}

void org_106power_PowerNVBCM5719::quiet(void)
{
    card->configWrite32(BGE_PCI_MISC_CTL, MISC_CONTROL | BGE_PCIMISCCTL_MASK_PCI_INTR);
    put(BGE_MBX_IRQ0_LO, 1);
}

void org_106power_PowerNVBCM5719::setRing(UInt32 at, UInt64 host, UInt32 lengthFlags)
{
    memorySet(at, (UInt32)(host >> 32));
    memorySet(at + 4, (UInt32)host);
    memorySet(at + 8, lengthFlags);
}

void org_106power_PowerNVBCM5719::setAddress(void)
{
    const UInt8 *b = address.bytes;

    /* the first place of four: the others may be the management processor's */
    set(BGE_MAC_ADDR1_LO, b[0] << 8 | b[1]);
    put(BGE_MAC_ADDR1_HI, (UInt32)b[2] << 24 | b[3] << 16 | b[4] << 8 | b[5]);
}

void org_106power_PowerNVBCM5719::setFilter(void)
{
    for (int i = 0; i < 4; i++)
        set(BGE_MAR0 + 4 * i, multicast[i]);
    put(BGE_RX_MODE, (get(BGE_RX_MODE) & ~BGE_RXMODE_RX_PROMISC) | (promiscuous ? BGE_RXMODE_RX_PROMISC : 0));
    IODelay(10);
}

/* after a reset, with the rings filled: every block of the chip, in the guide's order (7.1). bge_chipinit, bge_blockinit, bge_init */
bool org_106power_PowerNVBCM5719::startChip(void)
{
    const UInt8 *b = address.bytes;
    bool longFrames = largest > kIOEthernetMaxPacketSize;
    UInt16 payload = expressCapability ? card->configRead16(expressCapability + 8) >> 5 & 7 : 0;
    UInt32 i;

    /* writes in pieces of the bus's payload; whole cache lines; the workaround for a tag that is misread */
    card->configWrite32(BGE_PCI_DMA_RW_CTL, (card->configRead32(BGE_PCI_DMA_RW_CTL) & ~(BGE_PCIDMARWCTL_WR_WAT |
                        BGE_PCIDMARWCTL_DIS_CACHE_ALIGNMENT)) | BGE_PCIDMARWCTL_WR_WAT_SHIFT(payload ? 7 : 3) |
                        BGE_PCIDMARWCTL_TAGGED_STATUS_WA);
    set(BGE_MODE_CTL, SWAPS | BGE_MODECTL_MAC_ATTN_INTR | BGE_MODECTL_HOST_SEND_BDS | BGE_MODECTL_TX_NO_PHDR_CSUM |
        BGE_MODECTL_STACKUP);
    set(BGE_MISC_CFG, (get(BGE_MISC_CFG) & ~0xff) | BGE_32BITTIME_66MHZ);
    if (byMessage)
        set(BGE_MSI_MODE, (get(BGE_MSI_MODE) & ~BGE_MSIMODE_ONE_SHOT_DISABLE) | BGE_MSIMODE_ENABLE);

    /* the chip's own memory for frames: guide, table 38 and 6.5.3 */
    set(BGE_BMAN_MBUFPOOL_READDMA_LOWAT, 0);
    set(BGE_BMAN_MBUFPOOL_MACRX_LOWAT, longFrames ? 0x7e : 0x2a);
    set(BGE_BMAN_MBUFPOOL_HIWAT, longFrames ? 0xea : 0xa0);
    set(BGE_BMAN_DMA_DESCPOOL_LOWAT, 5);
    set(BGE_BMAN_DMA_DESCPOOL_HIWAT, 10);
    set(BGE_BMAN_MODE, BGE_BMANMODE_ENABLE | BGE_BMANMODE_ATTN | BGE_BMANMODE_NO_TX_UNDERRUN);
    for (i = 0; !(get(BGE_BMAN_MODE) & BGE_BMANMODE_ENABLE); i++) {
        if (i == 2000) {
            say("the chip's buffers do not start");
            return false;
        }
        IODelay(10);
    }
    set(BGE_FTQ_RESET, 0xffffffff);
    set(BGE_FTQ_RESET, 0);
    for (i = 0; get(BGE_FTQ_RESET); i++) {
        if (i == 2000) {
            say("the chip's queues do not start");
            return false;
        }
        IODelay(10);
    }

    /* the rings of buffers. The chip has a place for each in its memory and is not told another (guide 7.1, step 16) */
    set(BGE_RBDI_STD_REPL_THRESH, 25);
    set(BGE_RBDI_JUMBO_REPL_THRESH, 16);
    set(BGE_STD_REPL_LWM, 0x20);
    set(BGE_JUMBO_REPL_LWM, 0x10);
    set(BGE_RX_STD_RCB_HADDR_HI, (UInt32)(where(offsetof(Shared, standard)) >> 32));
    set(BGE_RX_STD_RCB_HADDR_LO, (UInt32)where(offsetof(Shared, standard)));
    set(BGE_RX_STD_RCB_MAXLEN_FLAGS, BGE_RCB_MAXLEN_FLAGS(STANDARD, STANDARD_SIZE << 2));
    set(BGE_RX_JUMBO_RCB_HADDR_HI, (UInt32)(where(offsetof(Shared, jumbo)) >> 32));
    set(BGE_RX_JUMBO_RCB_HADDR_LO, (UInt32)where(offsetof(Shared, jumbo)));
    set(BGE_RX_JUMBO_RCB_MAXLEN_FLAGS, BGE_RCB_MAXLEN_FLAGS(JUMBO, BGE_RCB_FLAG_USE_EXT_RX_BD |
        (longFrames ? 0 : BGE_RCB_FLAG_RING_DISABLED)));
    for (i = 1; i < 4; i++)
        memorySet(BGE_SEND_RING_RCB + 16 * i + 8, BGE_RCB_FLAG_RING_DISABLED);
    for (i = 1; i < 17; i++)
        memorySet(BGE_RX_RETURN_RING_RCB + 16 * i + 8, BGE_RCB_FLAG_RING_DISABLED);
    setRing(BGE_SEND_RING_RCB, where(offsetof(Shared, sends)), BGE_RCB_MAXLEN_FLAGS(SENDS, 0));
    setRing(BGE_RX_RETURN_RING_RCB, where(offsetof(Shared, returns)), BGE_RCB_MAXLEN_FLAGS(RETURNS, 0));
    put(BGE_MBX_IRQ0_LO, 1);
    set(BGE_MBX_TX_HOST_PROD0_LO, 0);
    set(BGE_MBX_RX_CONS0_LO, 0);

    setAddress();
    set(BGE_TX_RANDOM_BACKOFF, (b[0] + b[1] + b[2] + b[3] + b[4] + b[5]) & BGE_TX_BACKOFF_SEED_MASK);
    set(BGE_RX_MTU, largest + 4);                       /* and a VLAN's tag */
    set(BGE_TX_LENGTHS, 0x2620);
    set(BGE_RX_RULES_CFG, 0x08);                        /* what no rule names goes to the first ring */
    set(BGE_RXLP_CFG, 0x181);
    set(BGE_RXLP_STATS_ENABLE_MASK, 0x007bffff);
    set(BGE_RXLP_STATS_CTL, 1);
    set(BGE_SDI_STATS_ENABLE_MASK, 0x00ffffff);
    set(BGE_SDI_STATS_CTL, BGE_SDISTATSCTL_ENABLE | BGE_SDISTATSCTL_FASTER);

    /* the status block */
    if (!stopBlock(BGE_HCC_MODE, BGE_HCCMODE_ENABLE))
        return false;
    set(BGE_HCC_RX_COAL_TICKS, RECEIVE_TICKS);
    set(BGE_HCC_TX_COAL_TICKS, SEND_TICKS);
    set(BGE_HCC_RX_MAX_COAL_BDS, RECEIVE_FRAMES);
    set(BGE_HCC_TX_MAX_COAL_BDS, SEND_FRAMES);
    set(BGE_HCC_RX_MAX_COAL_BDS_INT, FRAMES_MEANWHILE);
    set(BGE_HCC_TX_MAX_COAL_BDS_INT, FRAMES_MEANWHILE);
    set(BGE_HCC_STATUSBLK_ADDR_HI, (UInt32)(where(offsetof(Shared, status)) >> 32));
    set(BGE_HCC_STATUSBLK_ADDR_LO, (UInt32)where(offsetof(Shared, status)));
    set(BGE_HCC_MODE, BGE_HCCMODE_ENABLE | BGE_STATBLKSZ_32BYTE | FRESH_TICKS);
    set(BGE_RBDC_MODE, BGE_RBDCMODE_ENABLE | BGE_RBDCMODE_ATTN);
    set(BGE_RXLP_MODE, BGE_RXLPMODE_ENABLE);
    put(BGE_MAC_MODE, get(BGE_MAC_MODE) | BGE_MACMODE_TXDMA_ENB | BGE_MACMODE_RXDMA_ENB | BGE_MACMODE_FRMHDR_DMA_ENB |
        BGE_MACMODE_RX_STATS_CLEAR | BGE_MACMODE_TX_STATS_CLEAR | BGE_MACMODE_RX_STATS_ENB | BGE_MACMODE_TX_STATS_ENB |
        (managed ? APE_FRAMES : 0));
    IODelay(40);
    put(BGE_MISC_LOCAL_CTL, get(BGE_MISC_LOCAL_CTL) | BGE_MLC_INTR_ONATTN);
    IODelay(100);

    /* the two that read and write the host's memory */
    put(BGE_WDMA_MODE, BGE_WDMAMODE_ENABLE | BGE_WDMAMODE_ALL_ATTNS | BGE_WDMAMODE_STATUS_TAG_FIX);
    IODelay(40);
    set(BGE_RDMA_RSRVCTRL, get(BGE_RDMA_RSRVCTRL) | BGE_RDMA_RSRVCTRL_FIFO_OFLW_FIX);
    set(BGE_RDMA_LSO_CRPTEN_CTRL, get(BGE_RDMA_LSO_CRPTEN_CTRL) | BGE_RDMA_LSO_CRPTEN_CTRL_BLEN_BD_4K |
        BGE_RDMA_LSO_CRPTEN_CTRL_BLEN_LSO_4K);
    /* the bits for segments cut by the chip are needed for the sums too (guide 6.3) */
    put(BGE_RDMA_MODE, BGE_RDMAMODE_ENABLE | BGE_RDMAMODE_ALL_ATTNS | BGE_RDMAMODE_FIFO_LONG_BURST | BGE_RDMAMODE_TSO4_ENABLE |
        BGE_RDMAMODE_TSO6_ENABLE);
    IODelay(40);
    /* tg3.c tg3_reset_hw: with nonsense in these four the chip thinks its memory full; the bit goes after the first frames */
    lengthsLimited = false;
    for (i = 0; i < BGE_NUM_RDMA_CHANNELS; i++)
        lengthsLimited |= get(BGE_RDMA_LENGTH + 4 * i) > LARGEST;
    if (lengthsLimited) {
        set(BGE_RDMA_LSO_CRPTEN_CTRL, get(BGE_RDMA_LSO_CRPTEN_CTRL) | BGE_RDMA_TX_LENGTH_WA_5719);
        say("the workaround for the lengths of the read engine is on");
    }

    set(BGE_RDC_MODE, BGE_RDCMODE_ENABLE | BGE_RDCMODE_ATTN);
    set(BGE_SDC_MODE, BGE_SDCMODE_ENABLE);
    set(BGE_SBDC_MODE, BGE_SBDCMODE_ENABLE | BGE_SBDCMODE_ATTN);
    set(BGE_RBDI_MODE, BGE_RBDIMODE_ENABLE | BGE_RBDIMODE_ATTN);
    set(BGE_RDBDI_MODE, BGE_RDBDIMODE_ENABLE | BGE_RDBDIMODE_BADRINGSZ_ATTN);
    set(BGE_SDI_MODE, BGE_SDIMODE_ENABLE);
    set(BGE_SBDI_MODE, BGE_SBDIMODE_ENABLE | BGE_SBDIMODE_ATTN);
    set(BGE_SRS_MODE, BGE_SRSMODE_ENABLE | BGE_SRSMODE_ATTN);

    put(BGE_TX_MODE, BGE_TXMODE_ENABLE | BGE_TXMODE_MBUF_LOCKUP_FIX);
    IODelay(100);
    set(BGE_RX_MODE, BGE_RXMODE_ENABLE | BGE_RXMODE_IPV6_ENABLE | BGE_RXMODE_RX_KEEP_VLAN_DIAG);
    setFilter();
    set(BGE_MAC_LED_CTL, 0x800);                        /* the PHY's own (guide 7.1, step 67) */
    set(BGE_MAX_RX_FRAME_LOWAT, 2);
    /* no pauses on the wire for Energy Efficient Ethernet, whatever the boot code has set */
    set(CPMU_EEE_MODE, get(CPMU_EEE_MODE) & ~CPMU_EEE_LPI);
    set(BGE_MAC_STS, LINK_EVENTS);
    set(BGE_MI_STS, BGE_MISTS_LINK);
    put(BGE_MAC_EVT_ENB, BGE_EVTENB_LINK_CHANGED);
    return true;
}

/* ---- memory ------------------------------------------------------------------------------------------------------------- */

bool org_106power_PowerNVBCM5719::makeShared(void)
{
    IODMACommand::Segment64 piece;
    IOMapper *mapper = IOMapper::copyMapperForDevice(card);
    UInt64 done = 0;
    UInt32 count = 1;
    addr64_t mask = 0;
    bool ok = false;

    if (mapper && mapper->getBypassMask(&mask) && mask) {
        direct = mask;
        command = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0, IODMACommand::kBypassed, 0, 1, mapper);
        /* at a multiple of 128 KiB: so it crosses no boundary of 4 GiB */
        memory = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
                                                                  sizeof(Shared), 0x0000fffffffe0000ULL);
        ok = command && memory && command->setMemoryDescriptor(memory) == kIOReturnSuccess &&
             command->gen64IOVMSegments(&done, &piece, &count) == kIOReturnSuccess && count == 1 && piece.fLength >= sizeof(Shared) &&
             !crosses(piece.fIOVMAddr, sizeof(Shared));
    }
    if (mapper)
        mapper->release();
    if (!ok)
        return false;
    shared = (volatile Shared *)memory->getBytesNoCopy();
    sharedAddress = piece.fIOVMAddr;
    bzero((void *)shared, sizeof(Shared));
    return true;
}

/* the packet to the ring's next place; false when it cannot be described */
bool org_106power_PowerNVBCM5719::give(Producer *ring, mbuf_t packet)
{
    IOPhysicalSegment piece[JUMBO_PARTS];
    UInt32 at = ring->next % ring->count, count, i;
    bool more = ring == &jumbo;
    volatile Buffer *first = more ? &shared->jumbo[at].first : &shared->standard[at];
    volatile JumboBuffer *j = &shared->jumbo[at];

    count = receiveCursor->getPhysicalSegments(packet, piece, more ? JUMBO_PARTS : 1);
    if (!count || ring->packets[at])
        return false;
    first->high = (UInt32)((piece[0].location | direct) >> 32);
    first->low = (UInt32)piece[0].location;
    first->indexLength = at << 16 | (UInt32)piece[0].length;
    first->flags = BGE_RXBDFLAG_END | (more ? BGE_RXBDFLAG_JUMBO_RING : 0);
    first->sums = first->errors = first->reserved = 0;
    first->cookie = COOKIE | (more ? COOKIE_JUMBO : 0) | at;
    if (more) {
        for (i = 1; i < JUMBO_PARTS; i++) {
            j->more[2 * i - 2] = i < count ? (UInt32)((piece[i].location | direct) >> 32) : 0;
            j->more[2 * i - 1] = i < count ? (UInt32)piece[i].location : 0;
        }
        j->lengths = (count > 1 ? (UInt32)piece[1].length << 16 : 0) | (count > 2 ? (UInt32)piece[2].length : 0);
        j->length3 = count > 3 ? (UInt32)piece[3].length << 16 : 0;
    }
    ring->packets[at] = packet;
    ring->next++;
    return true;
}

bool org_106power_PowerNVBCM5719::fill(Producer *ring, UInt32 size)
{
    ring->next = 0;
    /* one place stays empty: a ring that is full looks empty to the chip */
    while (ring->next < ring->count - 1) {
        mbuf_t packet = allocatePacket(size);

        if (!packet)
            return false;
        if (!give(ring, packet)) {
            freePacket(packet);
            return false;
        }
    }
    return true;
}

void org_106power_PowerNVBCM5719::dropPackets(void)
{
    static const UInt32 counts[] = { SENDS, STANDARD, JUMBO };
    mbuf_t *all[] = { sending, standardPackets, jumboPackets };

    for (int r = 0; r < 3; r++) {
        for (UInt32 i = 0; i < counts[r]; i++) {
            if (all[r][i])
                freePacket(all[r][i]);
            all[r][i] = 0;
        }
    }
}

/* ---- sending ------------------------------------------------------------------------------------------------------------ */

/*
 * The packet's pieces as the chip can read them. It fails with one of 8 bytes or less and with one that ends less than 8 bytes before
 * a boundary of 4 GiB (tg3.c tg3_tx_frag_set). Such a piece goes, with a few bytes of its neighbour, by way of the memory beside
 * its descriptor.
 */
UInt32 org_106power_PowerNVBCM5719::pieces(mbuf_t packet, UInt64 *place, UInt32 *length, UInt32 count, const IOPhysicalSegment *from)
{
    const UInt32 LITTLE = 8, SHARE = 16;
    UInt32 made = 0, offset = 0, little = 0, i, slot, take, whole;

#define BESIDE(start, size) do { \
        slot = (nextToSend + made) % SENDS; \
        mbuf_copydata(packet, start, size, (void *)shared->spare[slot]); \
        place[made] = where(offsetof(Shared, spare) + slot * SPARE); \
        length[made++] = size; \
    } while (0)

    for (i = 0; i < count; i++) {
        UInt64 at = from[i].location | direct;
        UInt32 size = (UInt32)from[i].length;

        whole = size;
        if (little) {                           /* the last piece was too short: it takes some of this one */
            take = size < SHARE ? size : SHARE;
            if (little + take > LITTLE) {
                BESIDE(offset - little, little + take);
                little = 0;
                at += take;
                size -= take;
            }
        }
        if (size && size <= LITTLE)
            little += size;
        else if (size && crosses(at, size)) {
            take = size > 2 * SHARE + LITTLE ? SHARE : size;
            if (size > take) {
                place[made] = at;
                length[made++] = size - take;
            }
            for (UInt32 left = take; left; left -= take) {
                take = left < SPARE ? left : SPARE;
                BESIDE(offset + whole - left, take);
            }
        } else if (size) {
            place[made] = at;
            length[made++] = size;
        }
        offset += whole;
    }
    if (little) {                               /* the packet's end: some of the piece before it goes along */
        if (!made)
            return 0;
        take = length[made - 1] > LITTLE + SHARE ? SHARE : length[made - 1];
        if (take == length[made - 1])
            made--;
        else
            length[made - 1] -= take;
        BESIDE(offset - little - take, little + take);
    }
#undef BESIDE
    return made;
}

/* on the work loop, which the family's queue sees to */
UInt32 org_106power_PowerNVBCM5719::outputPacket(mbuf_t packet, void *)
{
    IOPhysicalSegment found[PARTS];
    UInt64 place[ROOM];
    UInt32 length[ROOM], count, i, demand, flags = 0, at = 0;

    if (!running || !linked) {
        freePacket(packet);
        return kIOReturnOutputDropped;
    }
    if (freeToSend() < ROOM)
        sent();
    if (freeToSend() < ROOM) {
        stalled = true;
        return kIOReturnOutputStall;
    }
    count = sendCursor->getPhysicalSegmentsWithCoalesce(packet, found, PARTS);
    if (!count || !(count = pieces(packet, place, length, count, found))) {
        stats->outputErrors++;
        freePacket(packet);
        return kIOReturnOutputDropped;
    }
    /* the system has put the pseudo header's sum into TCP's: BGE_MODECTL_TX_NO_PHDR_CSUM */
    getChecksumDemand(packet, kChecksumFamilyTCPIP, &demand);
    if (demand & kChecksumIP)
        flags |= BGE_TXBDFLAG_IP_CSUM;
    if (demand & kChecksumTCP)
        flags |= BGE_TXBDFLAG_TCP_UDP_CSUM;
    if (mbuf_pkthdr_len(packet) > kIOEthernetMaxPacketSize)
        flags |= BGE_TXBDFLAG_JUMBO_FRAME;
    for (i = 0; i < count; i++) {
        volatile SendDescriptor *d = &shared->sends[at = nextToSend];

        d->high = (UInt32)(place[i] >> 32);
        d->low = (UInt32)place[i];
        d->lengthFlags = length[i] << 16 | flags | (i == count - 1 ? BGE_TXBDFLAG_END : 0);
        d->tag = 0;
        nextToSend = (at + 1) % SENDS;
    }
    sending[at] = packet;
    stats->outputPackets++;
    sentFrames++;
    sync();
    set(BGE_MBX_TX_HOST_PROD0_LO, nextToSend);
    return kIOReturnOutputSuccess;
}

/* frees what the chip has read */
void org_106power_PowerNVBCM5719::sent(void)
{
    UInt32 done = shared->status.indexes >> 16;

    if (done >= SENDS)
        return;
    sync();
    while (nextSent != done) {
        if (sending[nextSent])
            freePacket(sending[nextSent], kDelayFree);
        sending[nextSent] = 0;
        nextSent = (nextSent + 1) % SENDS;
    }
    releaseFreePackets();
}

/* ---- receiving ---------------------------------------------------------------------------------------------------------- */

void org_106power_PowerNVBCM5719::received(void)
{
    UInt32 end = shared->status.indexes & 0xffff, before[2] = { standard.next, jumbo.next }, length, flags, sums, place, checked, count = 0;
    volatile Buffer *b;
    Producer *ring;
    mbuf_t packet, buffer;
    bool replaced;

    if (end >= RETURNS)
        return;
    sync();
    while (nextReturned != end) {
        b = &shared->returns[nextReturned];
        flags = b->flags;
        sums = b->sums;
        length = b->indexLength & 0xffff;
        place = b->cookie & 0xffff;
        ring = b->cookie & COOKIE_JUMBO ? &jumbo : &standard;
        nextReturned = (nextReturned + 1) % RETURNS;
        if ((b->cookie & 0xff000000) != COOKIE || place >= ring->count || !ring->packets[place]) {
            LOG("a frame in a buffer that is not the driver's, cookie 0x%08x", (unsigned)b->cookie);
            stats->inputErrors++;
            continue;
        }
        packet = 0;
        if ((flags & BGE_RXBDFLAG_ERROR) || length <= kIOEthernetCRCSize || length > largest + 4)
            stats->inputErrors++;
        else {
            length -= kIOEthernetCRCSize;
            if (!(packet = replaceOrCopyPacket(&ring->packets[place], length, &replaced)))
                etherStats->dot3RxExtraEntry.resourceErrors++;
        }
        /* the buffer, a new one or the old, back to the chip. They return in their order: the ring's next place is empty */
        buffer = ring->packets[place];
        ring->packets[place] = 0;
        if (!give(ring, buffer)) {
            freePacket(buffer);
            stats->inputErrors++;
            say("a receive buffer is lost");
        }
        if (!packet)
            continue;
        if (!(flags & BGE_RXBDFLAG_IPV6)) {
            checked = (flags & BGE_RXBDFLAG_IP_CSUM) && !(b->errors >> 16 & BGE_RXERRFLAG_IP_CSUM_NOK) ? kChecksumIP : 0;
            if ((flags & BGE_RXBDFLAG_TCP_UDP_CSUM) && (sums & 0xffff) == 0xffff)
                checked |= kChecksumTCP | kChecksumUDP;
            /* a sum that is not good is left to the system to find so */
            setChecksumResult(packet, kChecksumFamilyTCPIP, checked, checked);
        }
        stats->inputPackets++;
        interface->inputPacket(packet, length, IOEthernetInterface::kInputOptionQueuePacket);
        if (++count % 32 == 0) {
            sync();
            set(BGE_MBX_RX_STD_PROD_LO, standard.next % STANDARD);
        }
    }
    sync();
    set(BGE_MBX_RX_CONS0_LO, nextReturned);
    if (standard.next != before[0])
        set(BGE_MBX_RX_STD_PROD_LO, standard.next % STANDARD);
    if (jumbo.next != before[1])
        set(BGE_MBX_RX_JUMBO_PROD_LO, jumbo.next % JUMBO);
    if (count)
        interface->flushInputQueue();
}

/* ---- interrupts --------------------------------------------------------------------------------------------------------- */

/* in the interrupt itself. A message is this port's alone, and the chip has masked itself. The line may be another device's too:
   tg3.c tg3_interrupt_tagged */
bool org_106power_PowerNVBCM5719::interrupt(OSObject *owner, IOFilterInterruptEventSource *)
{
    org_106power_PowerNVBCM5719 *self = (org_106power_PowerNVBCM5719 *)owner;

    if (self->byMessage)
        return true;
    if (!self->running)
        return false;
    if (self->shared->status.tag == self->filterTag && (self->get(BGE_PCI_PCISTATE) & BGE_PCISTATE_INTR_NOT_ACTIVE))
        return false;
    self->filterTag = self->shared->status.tag;
    self->put(BGE_MBX_IRQ0_LO, 1);
    return true;
}

/* everything up to the status block's last tag, then that tag to the chip, which allows the next interrupt */
void org_106power_PowerNVBCM5719::poll(void)
{
    UInt32 word;

    for (int rounds = 0; rounds < 16; rounds++) {
        lastTag = shared->status.tag;
        sync();
        word = shared->status.word;
        if (word & BGE_STATFLAG_LINKSTATE_CHANGED) {
            shared->status.word = word & ~BGE_STATFLAG_LINKSTATE_CHANGED;
            link();
        }
        received();
        sent();
        if (word & BGE_STATFLAG_ERROR) {
            troubles();
            if (!running)
                return;
        }
        if (shared->status.tag == lastTag)
            break;
    }
    if (stalled && freeToSend() >= ROOM) {
        stalled = false;
        queue->service();
    }
    set(BGE_MBX_IRQ0_LO, lastTag << 24);
}

void org_106power_PowerNVBCM5719::work(OSObject *owner, IOInterruptEventSource *, int)
{
    org_106power_PowerNVBCM5719 *self = (org_106power_PowerNVBCM5719 *)owner;

    if (!self->running)
        return;
    self->quietTicks = 0;
    self->poll();
}

/* the chip calls for attention: tg3.c tg3_process_error */
void org_106power_PowerNVBCM5719::troubles(void)
{
    UInt32 reading = get(BGE_RDMA_STATUS), writing = get(BGE_WDMA_STATUS), flow = get(HCC_FLOW_ATTENTION);

    if (!reading && !writing && !(flow & ~FLOW_LOW_BUFFERS)) {
        if (flow)
            set(HCC_FLOW_ATTENTION, flow);
        return;
    }
    LOG("trouble: reading memory 0x%08x, writing 0x%08x, flow 0x%08x: started anew", (unsigned)reading, (unsigned)writing,
        (unsigned)flow);
    down();
    if (!up())
        say("not started again");
}

/* once a second */
void org_106power_PowerNVBCM5719::tick(void)
{
    if (!running)
        return;
    if (!linked || (get(CPMU_STATUS) & CPMU_STATUS_NO_LINK) == CPMU_STATUS_NO_LINK)
        link();
    if (lengthsLimited && sentFrames > BGE_NUM_RDMA_CHANNELS) {
        set(BGE_RDMA_LSO_CRPTEN_CTRL, get(BGE_RDMA_LSO_CRPTEN_CTRL) & ~BGE_RDMA_TX_LENGTH_WA_5719);
        lengthsLimited = false;
    }
    /* counters that go back to 0 when read */
    etherStats->dot3RxExtraEntry.overruns += get(BGE_RXLP_LOCSTAT_OUT_OF_BDS);
    etherStats->dot3StatsEntry.missedFrames += get(BGE_RXLP_LOCSTAT_IFIN_DROPS);
    stats->inputErrors += get(BGE_RXLP_LOCSTAT_IFIN_ERRORS);

    if (shared->status.tag != lastTag) {
        if (++quietTicks == 2)
            LOG("no interrupt though the status block says 0x%02x after 0x%02x: the timer does the work", (unsigned)shared->status.tag,
                (unsigned)lastTag);
        if (quietTicks >= 2)
            poll();
    }
    if (!running)
        return;
    sent();
    if (nextSent == nextToSend || nextSent != watched) {
        watched = nextSent;
        idle = 0;
    } else if (++idle == STUCK) {
        LOG("nothing sent for %d s, descriptor %u of %u: started anew", STUCK, (unsigned)nextSent, (unsigned)nextToSend);
        etherStats->dot3TxExtraEntry.timeouts++;
        down();
        if (!up())
            say("not started again");
    }
}

void org_106power_PowerNVBCM5719::ticked(OSObject *owner, IOTimerEventSource *timer)
{
    ((org_106power_PowerNVBCM5719 *)owner)->tick();
    timer->setTimeoutMS(TICK);
}

/* ---- on and off --------------------------------------------------------------------------------------------------------- */

/* the port to work, on the work loop */
bool org_106power_PowerNVBCM5719::up(void)
{
    bool longFrames = largest > kIOEthernetMaxPacketSize;

    apeTell(STARTING);
    if (firmware & BGE_HWCFG_ASF)
        memorySet(DRIVER_STATE, DRIVER_STATE_START);
    if (!reset())
        return false;
    bzero((void *)shared, offsetof(Shared, spare));
    nextToSend = nextSent = nextReturned = 0;
    lastTag = filterTag = 0;
    idle = quietTicks = 0;
    stalled = false;
    if (!fill(&standard, STANDARD_SIZE) || (longFrames && !fill(&jumbo, JUMBO_SIZE))) {
        say("no memory for the receive buffers");
        dropPackets();
        return false;
    }
    sync();
    if (!startChip()) {
        stopChip();
        dropPackets();
        return false;
    }
    if (firmware & BGE_HWCFG_ASF)
        memorySet(DRIVER_STATE, DRIVER_STATE_START | DRIVER_STATE_DONE);
    set(BGE_MBX_RX_STD_PROD_LO, standard.next % STANDARD);
    if (longFrames)
        set(BGE_MBX_RX_JUMBO_PROD_LO, jumbo.next % JUMBO);
    phyStart();
    setLinkStatus(kIONetworkLinkValid);
    running = true;
    link();
    /* interrupts, and one at once */
    card->configWrite32(BGE_PCI_MISC_CTL, MISC_CONTROL);
    put(BGE_MBX_IRQ0_LO, 0);
    set(BGE_HCC_MODE, get(BGE_HCC_MODE) | BGE_HCCMODE_COAL_NOW);
    LOG("started, frames up to %u bytes", (unsigned)largest);
    return true;
}

/* and to rest. Its link stays for the management processor */
void org_106power_PowerNVBCM5719::down(void)
{
    running = false;
    stopChip();
    if (firmware & BGE_HWCFG_ASF)
        memorySet(DRIVER_STATE, DRIVER_STATE_UNLOAD);
    if (reset())
        apeTell(STOPPING);
    if (firmware & BGE_HWCFG_ASF)
        memorySet(DRIVER_STATE, DRIVER_STATE_UNLOAD | DRIVER_STATE_DONE);
    quiet();
    dropPackets();
}

/* the interface goes up; on the work loop */
IOReturn org_106power_PowerNVBCM5719::enable(IONetworkInterface *)
{
    if (running)
        return kIOReturnSuccess;
    if (!up())
        return kIOReturnIOError;
    queue = getOutputQueue();
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(TICK);
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVBCM5719::disable(IONetworkInterface *)
{
    timer->cancelTimeout();
    if (queue) {
        queue->stop();
        queue->flush();
    }
    if (running)
        down();
    linked = false;
    setLinkStatus(kIONetworkLinkValid);
    say("stopped");
    return kIOReturnSuccess;
}

/* ---- the family's calls ------------------------------------------------------------------------------------------------- */

bool org_106power_PowerNVBCM5719::createWorkLoop(void)
{
    workLoop = IOWorkLoop::workLoop();
    return workLoop != 0;
}

IOWorkLoop *org_106power_PowerNVBCM5719::getWorkLoop(void) const
{
    return workLoop;
}

IOOutputQueue *org_106power_PowerNVBCM5719::createOutputQueue(void)
{
    return IOGatedOutputQueue::withTarget(this, workLoop);
}

bool org_106power_PowerNVBCM5719::start(IOService *provider)
{
    OSData *number;
    UInt32 high, low;
    int type, index;

    if (!super::start(provider) || !(card = OSDynamicCast(IOPCIDevice, provider)))
        return false;
    card->retain();
    if (!wake()) {
        refuse("the firmware has given its registers no address");
        return false;
    }
    if (!card->findPCICapability(kIOPCIPCIExpressCapability, &expressCapability))
        expressCapability = 0;
    if (!card->findPCICapability(kIOPCIMSICapability, &messageCapability))
        messageCapability = 0;
    if (!(map = card->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0)) ||
        !(apeMap = card->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress2))) {
        refuse("its registers cannot be mapped");
        return false;
    }
    registers = (volatile UInt8 *)map->getVirtualAddress();
    ape = (volatile UInt8 *)apeMap->getVirtualAddress();

    card->configWrite32(BGE_PCI_MISC_CTL, MISC_CONTROL | BGE_PCIMISCCTL_MASK_PCI_INTR);
    chip = card->configRead32(BGE_PCI_GEN2_PRODID_ASICREV);
    if (chip >> 12 != BGE_ASICREV_BCM5719) {
        IOLog(NAME "%s: refused: chip 0x%08x is no BCM5719\n", card->getName(), (unsigned)chip);
        return false;
    }
    if ((number = OSDynamicCast(OSData, card->getProperty("ibm,opal-phbid", gIOServicePlane,
                                                          kIORegistryIterateRecursively | kIORegistryIterateParents))) &&
        number->getLength() >= 8)
        bridge = ((const UInt32 *)number->getBytesNoCopy())[1];
    /* the port is not always the PCI function: a hypervisor may give one alone, as function 0 */
    function = get(CPMU_STATUS) >> CPMU_STATUS_FUNCTION;
    phy = function + 1;
    if (get(BGE_SGDIG_STS) & BGE_SGDIGSTS_IS_SERDES) {
        refuse("a fibre port");
        return false;
    }
    LOG("BCM5719 revision A%u at PCI %u:%u.%u, %s", (unsigned)(chip & 15), card->getBusNumber(), card->getDeviceNumber(),
        card->getFunctionNumber(), card->getName());
    card->configWrite32(BGE_PCI_PCISTATE, card->configRead32(BGE_PCI_PCISTATE) | APE_ALLOWED);
    apeStart();

    largest = kIOEthernetMaxPacketSize;
    if (!reset()) {
        refuse("no reset");
        return false;
    }
    quiet();
    card->setBusMasterEnable(true);
    apeTell(STOPPING);                          /* until the interface goes up */

    /* the boot code has left the address in the chip's memory; else it is where the MAC compares it. tg3.c tg3_get_device_address */
    high = memoryGet(STATION_HIGH);
    low = memoryGet(STATION_HIGH + 4);
    if (high >> 16 != STATION_SIGN) {
        high = get(BGE_MAC_ADDR1_LO);
        low = get(BGE_MAC_ADDR1_HI);
        say("no address in the chip's memory, the MAC's is taken");
    }
    for (int i = 0; i < 6; i++)
        address.bytes[i] = (UInt8)(i < 2 ? high >> 8 * (1 - i) : low >> 8 * (5 - i));
    if ((address.bytes[0] & 1) || !((high & 0xffff) | low)) {
        IOLog(NAME "%s: refused: no address of its own (0x%08x 0x%08x)\n", card->getName(), (unsigned)high, (unsigned)low);
        return false;
    }

    standard.packets = standardPackets;
    standard.count = STANDARD;
    jumbo.packets = jumboPackets;
    jumbo.count = JUMBO;
    sendCursor = IOMbufNaturalMemoryCursor::withSpecification(PAGE_SIZE, PARTS);
    receiveCursor = IOMbufNaturalMemoryCursor::withSpecification(PAGE_SIZE, JUMBO_PARTS);
    if (!sendCursor || !receiveCursor || !makeShared()) {
        refuse(direct ? "no memory for its rings" : "no way to the memory past the bridge's table");
        return false;
    }

    /* a message where the chip has one, else the line, which is interrupt 0 */
    for (index = 0; card->getInterruptType(index, &type) == kIOReturnSuccess && !(type & kIOInterruptTypePCIMessaged); index++)
        ;
    if (card->getInterruptType(index, &type) != kIOReturnSuccess)
        index = type = 0;
    byMessage = (type & kIOInterruptTypePCIMessaged) != 0;
    source = IOFilterInterruptEventSource::filterInterruptEventSource(this, work, interrupt, card, index);
    timer = IOTimerEventSource::timerEventSource(this, ticked);
    if (!source || workLoop->addEventSource(source) != kIOReturnSuccess || !timer ||
        workLoop->addEventSource(timer) != kIOReturnSuccess) {
        refuse("no interrupt");
        return false;
    }
    source->enable();
    setProperty("InterruptsByMessage", byMessage);
    setProperty("Bridge", bridge, 32);
    setProperty("Port", function, 32);
    LOG("address %02x:%02x:%02x:%02x:%02x:%02x, interrupts by %s, boot code's word 0x%08x", address.bytes[0], address.bytes[1],
        address.bytes[2], address.bytes[3], address.bytes[4], address.bytes[5], byMessage ? "message" : "the line", (unsigned)firmware);

    if (!publishMedia() || !attachInterface((IONetworkInterface **)&interface, false)) {
        refuse("no interface");
        return false;
    }
    interface->registerService();
    return true;
}

void org_106power_PowerNVBCM5719::stop(IOService *provider)
{
    if (interface)
        detachInterface(interface, true);
    if (source)
        source->disable();
    if (timer)
        timer->cancelTimeout();
    if (registers)
        quiet();
    super::stop(provider);
}

IOReturn org_106power_PowerNVBCM5719::shutDown(OSObject *owner, void *, void *, void *, void *)
{
    org_106power_PowerNVBCM5719 *self = (org_106power_PowerNVBCM5719 *)owner;

    if (self->running) {
        self->down();
        self->say("given back to its firmware");
    }
    return kIOReturnSuccess;
}

/* only a driver in the power plane is told of a shutdown, and the family takes one out that has no power states. There must be two
   (xnu's IOService::registerPowerDriver); both are the same here, on */
IOReturn org_106power_PowerNVBCM5719::registerWithPolicyMaker(IOService *policyMaker)
{
    static IOPMPowerState on[2] = {
        { kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
        { kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
    };

    return policyMaker->registerPowerDriver(this, on, 2);
}

/* the chip must not write to the memory of what comes next, and its firmware is told that the driver goes */
void org_106power_PowerNVBCM5719::systemWillShutdown(IOOptionBits specifier)
{
    if (registers && getCommandGate())
        getCommandGate()->runAction(shutDown);
    super::systemWillShutdown(specifier);
}

void org_106power_PowerNVBCM5719::free(void)
{
    if (source) {
        workLoop->removeEventSource(source);
        source->release();
    }
    if (timer) {
        workLoop->removeEventSource(timer);
        timer->release();
    }
    if (interface)
        interface->release();
    dropPackets();
    if (command) {
        command->clearMemoryDescriptor();
        command->release();
    }
    if (memory)
        memory->release();
    if (sendCursor)
        sendCursor->release();
    if (receiveCursor)
        receiveCursor->release();
    if (apeMap)
        apeMap->release();
    if (map)
        map->release();
    if (card)
        card->release();
    if (workLoop)
        workLoop->release();
    super::free();
}

bool org_106power_PowerNVBCM5719::configureInterface(IONetworkInterface *netif)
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

IOReturn org_106power_PowerNVBCM5719::getHardwareAddress(IOEthernetAddress *result)
{
    *result = address;
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVBCM5719::setHardwareAddress(const IOEthernetAddress *wanted)
{
    address = *wanted;
    if (running)
        setAddress();
    return kIOReturnSuccess;
}

/* the list says which; none are wanted when there is no list */
IOReturn org_106power_PowerNVBCM5719::setMulticastMode(bool active)
{
    if (!active)
        setMulticastList(0, 0);
    return kIOReturnSuccess;
}

/* a table of 128 bits, one for the lowest 7 bits of the address's CRC: if_bge.c bge_iff */
IOReturn org_106power_PowerNVBCM5719::setMulticastList(IOEthernetAddress *list, UInt32 count)
{
    bzero(multicast, sizeof(multicast));
    for (UInt32 i = 0; i < count; i++) {
        UInt32 crc = 0xffffffff;

        for (int byte = 0; byte < 6; byte++) {
            crc ^= list[i].bytes[byte];
            for (int bit = 0; bit < 8; bit++)
                crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
        }
        multicast[crc >> 5 & 3] |= 1 << (crc & 31);
    }
    if (running)
        setFilter();
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVBCM5719::setPromiscuousMode(bool active)
{
    promiscuous = active;
    if (running)
        setFilter();
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVBCM5719::getMaxPacketSize(UInt32 *size) const
{
    /* the first revision fails with long frames: if_bge.c line 2700 */
    *size = chip == BGE_CHIPID_BCM5719_A0 ? (UInt32)kIOEthernetMaxPacketSize : (UInt32)LARGEST;
    return kIOReturnSuccess;
}

/* another MTU: the rings are other ones, so the port starts anew */
IOReturn org_106power_PowerNVBCM5719::setMaxPacketSize(UInt32 size)
{
    UInt32 most;

    getMaxPacketSize(&most);
    if (size > most)
        return kIOReturnBadArgument;
    if (size == largest)
        return kIOReturnSuccess;
    if (!running) {
        largest = size;
        return kIOReturnSuccess;
    }
    queue->stop();
    queue->flush();
    down();
    largest = size;
    if (!up())
        return kIOReturnIOError;
    queue->start();
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVBCM5719::selectMedium(const IONetworkMedium *medium)
{
    if (!medium || medium->getType() != kIOMediumEthernetAuto)
        return kIOReturnUnsupported;
    setCurrentMedium(medium);
    return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVBCM5719::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput)
{
    if (family != kChecksumFamilyTCPIP)
        return kIOReturnUnsupported;
    *mask = kChecksumIP | kChecksumTCP | (isOutput ? 0 : kChecksumUDP);
    return kIOReturnSuccess;
}

UInt32 org_106power_PowerNVBCM5719::getFeatures(void) const
{
    return kIONetworkFeatureMultiPages | kIONetworkFeatureSoftwareVlan;
}

const OSString *org_106power_PowerNVBCM5719::newVendorString(void) const
{
    return OSString::withCString("Broadcom");
}

const OSString *org_106power_PowerNVBCM5719::newModelString(void) const
{
    return OSString::withCString("BCM5719");
}
