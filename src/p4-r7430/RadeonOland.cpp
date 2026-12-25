/*
 * RadeonOland: see RadeonOland.h.
 *
 * Stage 1  the card is found, and its registers (BAR 2) and the window to its memory (BAR 0) are mapped.
 * Stage 2  the ROM is read and checked, and its tables are looked up; then the card is posted: reset if a driver before this one has
 *          used it, then the ROM's program ASIC_Init, unless the card is posted already.
 * Stage 3  the memory controller is started with its microcode, and a monitor on DisplayPort gets the mode it prefers.
 * Stage 4  the kernel's text comes to that screen when no other display has it, and Mac OS X gets the screen:
 *          RadeonOlandFramebuffer.cpp.
 * With no monitor there, or one of the stages failed, the ones before it stand and the system goes on without this screen.
 *
 * Boot-args, each over the value of the same meaning in the personality:
 *   oland_stage=0..4   how far to go (Stage); 0 leaves the card alone, which then goes to another driver; 3 ends with coloured bars
 *   oland_post=0       stage 2 only reads: the card is not posted (Post), and no later stage follows
 *   oland_trace=1      the registry gets each access to a register up to the end of the first mode (Trace)
 *
 * The registry has at this driver: Stage, the last stage done; Log, all that the driver said; ROM Error, why the ROM was not taken;
 * Registers, with oland_trace: two words an access, the register's number (its address divided by 4; bit 31 set: written) and
 * its value.
 *
 * Byte order. The registers are little-endian and swapped in readRegister and writeRegister alone. A bridge for PCI keeps bytes at
 * their addresses, so a word loaded from the ROM and stored as it is leaves the ROM's bytes in their order; the library puts the
 * tables' values together byte by byte.
 *
 * Copyright (c) 2026 Jordan Bettcher
 * Copyright (c) 2026 106power
 * SPDX-License-Identifier: MIT
 */
#include "RadeonOland.h"
#include "RadeonOlandFramebuffer.h"

#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/OSByteOrder.h>
#include <pexpert/pexpert.h>

#define NAME "RadeonOland: "

#define super IOService
OSDefineMetaClassAndStructors(org_106power_RadeonOland, IOService)

enum {
    kStageNone,
    kStageBars,             /* the card is found and mapped */
    kStagePosted,           /* the ROM's tables are read and the card is posted */
    kStageMode,             /* the memory controller runs, and a monitor shows a picture */
    kStageScreen,           /* the picture is the system's */
    kStageLast = kStageScreen
};

#define APERTURE_MOST   (256u << 20)    /* what of BAR 0 is mapped, as in Firebrand: enough for the picture and what the driver keeps */
#define ROM_OPEN        1               /* bit 0 of the ROM's BAR */
#define IMAGE_ROOM      0x10000         /* the tables' offsets have 16 bits: none leaves this, whatever a damaged ROM says */
#define LOG_ROOM        32768
#define TRACE_MOST      32768
#define BUS_BITS        40              /* of an address the card can put on its bus */
#define MEGABYTE        (1u << 20)

/* the memory controller's microcode, which build.sh puts here from its files */
struct microcode {
    const char *name;
    const UInt8 *bytes;
    UInt32 length;
};
extern "C" const struct microcode microcode[];

/* ---- what the library needs of the kernel ------------------------------------------------------------------------------- */

static uint32_t os_mmio_read32(void *cookie, uint32_t offset)
{
    return ((org_106power_RadeonOland *)cookie)->readRegister(offset);
}

static void os_mmio_write32(void *cookie, uint32_t offset, uint32_t value)
{
    ((org_106power_RadeonOland *)cookie)->writeRegister(offset, value);
}

static uint32_t os_cfg_read32(void *cookie, uint32_t offset)
{
    return ((org_106power_RadeonOland *)cookie)->device()->configRead32(offset);
}

static void os_cfg_write32(void *cookie, uint32_t offset, uint32_t value)
{
    ((org_106power_RadeonOland *)cookie)->device()->configWrite32(offset, value);
}

static void os_delay_us(void *, uint32_t usec)
{
    if (usec < 1000)
        IODelay(usec);
    else
        IOSleep((usec + 999) / 1000);
}

static uint64_t os_time_ms(void *)
{
    uint64_t now, nanoseconds;

    clock_get_uptime(&now);
    absolutetime_to_nanoseconds(now, &nanoseconds);
    return nanoseconds / 1000000;
}

/* IOFree wants the size back: it stands before the block */
#define HEAD 16

static void *os_alloc(void *, size_t size)
{
    vm_size_t whole = size + HEAD;
    UInt8 *block = (UInt8 *)IOMalloc(whole);

    if (!block)
        return 0;
    bzero(block, whole);
    *(vm_size_t *)block = whole;
    return block + HEAD;
}

static void os_free(void *, void *memory)
{
    UInt8 *block = (UInt8 *)memory - HEAD;

    IOFree(block, *(vm_size_t *)block);
}

static int os_firmware(void *, const char *name, const uint8_t **bytes, uint32_t *length)
{
    const struct microcode *file;

    for (file = microcode; file->name; file++)
        if (!strcmp(file->name, name)) {
            *bytes = file->bytes;
            *length = file->length;
            return 0;
        }
    return -ENOENT;
}

static void os_log(void *cookie, enum frb_log_level level, const char *format, va_list values)
{
    if (level != FRB_LOG_DEBUG)
        ((org_106power_RadeonOland *)cookie)->sayList(format, values);
}

void org_106power_RadeonOland::sayList(const char *format, va_list values)
{
    char line[256];
    UInt32 length;

    vsnprintf(line, sizeof(line), format, values);
    IOLog(NAME "%s\n", line);
    length = (UInt32)strlen(line);
    if (log && logLength + length + 2 <= LOG_ROOM) {
        bcopy(line, log + logLength, length);
        logLength += length;
        log[logLength++] = '\n';
        log[logLength] = 0;
    }
}

void org_106power_RadeonOland::say(const char *format, ...)
{
    va_list values;

    va_start(values, format);
    sayList(format, values);
    va_end(values);
}

/* a store waits for all stores before it, since the card may act on it; a load after it waits for it, as an index register has to be
   set before its data register is read */
UInt32 org_106power_RadeonOland::readRegister(UInt32 offset)
{
    UInt32 value = OSReadLittleInt32(registers, offset);

    OSSynchronizeIO();
    return value;
}

void org_106power_RadeonOland::writeRegister(UInt32 offset, UInt32 value)
{
    __asm__ volatile("sync" : : : "memory");
    OSWriteLittleInt32(registers, offset, value);
    OSSynchronizeIO();
}

static unsigned long long addressOf(IODeviceMemory *memory)
{
    IOByteCount length;

#ifdef __LP64__
    return memory->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
#else
    return memory->getPhysicalSegment64(0, &length);
#endif
}

/* ---- stage 1 ------------------------------------------------------------------------------------------------------------- */

/* the boot-arg, else what the personality has, else the value given */
static int setting(IOService *driver, const char *key, const char *argument, int value)
{
    OSObject *property = driver->getProperty(key);
    OSNumber *number = OSDynamicCast(OSNumber, property);
    int given;

    if (number)
        value = (int)number->unsigned32BitValue();
    else if (property)
        value = property == kOSBooleanTrue;
    if (PE_parse_boot_argn(argument, &given, sizeof(given)))
        value = given;
    return value;
}

IOService *org_106power_RadeonOland::probe(IOService *provider, SInt32 *score)
{
    if (setting(this, "Stage", "oland_stage", kStageLast) <= kStageNone)
        return 0;
    return super::probe(provider, score);
}

bool org_106power_RadeonOland::mapBars(void)
{
    IODeviceMemory *aperture = card->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0), *part;
    IODeviceMemory *own = card->getDeviceMemoryWithRegister(library.funcs->rmmio_bar);

    if (!aperture || !own) {
        say("the firmware gave %s no address", aperture ? "the registers" : "the card's memory");
        return false;
    }
    card->setMemoryEnable(true);
    registerMap = own->map();
    if (aperture->getLength() > APERTURE_MOST) {
        part = IODeviceMemory::withSubRange(aperture, 0, APERTURE_MOST);
        apertureMap = part ? part->map() : 0;
        if (part)
            part->release();
    } else {
        apertureMap = aperture->map();
    }
    if (!registerMap || !apertureMap) {
        say("no room in the kernel to map %s", registerMap ? "the card's memory" : "the registers");
        return false;
    }
    registers = (volatile UInt8 *)registerMap->getVirtualAddress();
    library.rmmio_size = (uint32_t)registerMap->getLength();
    library.aper = (volatile uint8_t *)apertureMap->getVirtualAddress();
    library.aper_size = apertureMap->getLength();
    say("BAR 0, the card's memory: %lu MB at 0x%llx, %lu MB of it mapped; BAR %u, the registers: %lu KB at 0x%llx",
        (unsigned long)(aperture->getLength() >> 20), addressOf(aperture),
        (unsigned long)(apertureMap->getLength() >> 20), (unsigned)(library.funcs->rmmio_bar - kIOPCIConfigBaseAddress0) / 4,
        (unsigned long)(registerMap->getLength() >> 10), addressOf(own));
    if (library.funcs->get_config_memsize(&library) == 0xffffffff) {
        say("the registers do not answer");
        return false;
    }
    return true;
}

/* ---- stage 2: the ROM ---------------------------------------------------------------------------------------------------- */

/* what is wrong with an image of the ROM, 0 for one that is whole and this card's */
const char *org_106power_RadeonOland::checkImage(const UInt8 *bytes, UInt32 length)
{
    UInt32 stated, data, i;
    UInt8 sum = 0;

    if (length < 512 || bytes[0] != 0x55 || bytes[1] != 0xaa)
        return "it does not begin as a ROM does";
    stated = bytes[2] * 512;
    if (!stated || stated > length || stated > IMAGE_ROOM)
        return "the length it states cannot be";
    for (i = 0; i < stated; i++)
        sum += bytes[i];
    if (sum) {
        say("the ROM's bytes add up to 0x%02x, not to 0", sum);
        return "its checksum is wrong: a byte or more of it is damaged";
    }
    /* the PCI data structure names the card */
    data = frb_get_le16(bytes, 0x18);
    if (data + 0x18 > stated || strncmp((const char *)bytes + data, "PCIR", 4))
        return "it has no PCI data structure";
    if (frb_get_le16(bytes, data + 4) != library.vendor || frb_get_le16(bytes, data + 6) != library.device)
        return "it is another card's";
    return 0;
}

/* from the card, through the ROM's BAR, which is opened for that alone */
bool org_106power_RadeonOland::imageFromCard(void)
{
    IODeviceMemory *memory = card->getDeviceMemoryWithRegister(kIOPCIConfigExpansionROMBase);
    UInt32 bar = card->configRead32(kIOPCIConfigExpansionROMBase), length, i;
    IOMemoryMap *map;
    volatile UInt32 *rom;

    if (!memory || !(bar & 0xfffff800)) {
        say("the firmware gave the card's ROM no address");
        return false;
    }
    map = memory->map();
    if (!map) {
        say("no room in the kernel to map the card's ROM");
        return false;
    }
    card->configWrite32(kIOPCIConfigExpansionROMBase, bar | ROM_OPEN);
    IODelay(1000);
    rom = (volatile UInt32 *)map->getVirtualAddress();
    length = min((UInt32)map->getLength(), IMAGE_ROOM);
    for (i = 0; i < length / 4; i++)
        ((UInt32 *)image)[i] = rom[i];
    OSSynchronizeIO();
    card->configWrite32(kIOPCIConfigExpansionROMBase, bar & ~ROM_OPEN);
    map->release();
    say("the card's ROM, %lu KB at 0x%llx, is read", (unsigned long)(memory->getLength() >> 10),
        addressOf(memory));
    imageLength = length;
    return true;
}

/* from the firmware, which may have put a copy at the card's node */
bool org_106power_RadeonOland::imageFromProperty(void)
{
    OSData *copy = OSDynamicCast(OSData, card->getProperty("rom-image"));

    if (!copy || !copy->getLength())
        return false;
    imageLength = min(copy->getLength(), IMAGE_ROOM);
    bcopy(copy->getBytesNoCopy(), image, imageLength);
    say("the firmware's copy of the ROM, %u bytes, is read", copy->getLength());
    return true;
}

bool org_106power_RadeonOland::loadImage(void)
{
    int source;

    image = (UInt8 *)IOMalloc(IMAGE_ROOM);
    if (!image) {
        trouble = "no memory for it";
        return false;
    }
    trouble = "there is none to read";
    for (source = 0; source < 2; source++) {
        const char *wrong;

        bzero(image, IMAGE_ROOM);
        if (!(source ? imageFromProperty() : imageFromCard()))
            continue;
        wrong = checkImage(image, imageLength);
        if (!wrong) {
            imageLength = image[2] * 512;
            library.bios = image;
            library.bios_size = imageLength;
            if (!frb_atombios_init(&library)) {
                trouble = 0;
                return true;
            }
            frb_atombios_fini(&library);
            wrong = "its tables cannot be found";
        }
        trouble = wrong;
        say("ERROR: this ROM is not used: %s", trouble);
    }
    dropImage();
    return false;
}

void org_106power_RadeonOland::dropImage(void)
{
    frb_atombios_fini(&library);
    library.bios = 0;
    if (image)
        IOFree(image, IMAGE_ROOM);
    image = 0;
}

/* ---- stage 3 ------------------------------------------------------------------------------------------------------------- */

/* The library names a page of the computer's memory to the card, for what the card reads where nothing is mapped for it. The
   address is the one on the card's bus, as the bridge has it. */
bool org_106power_RadeonOland::pageForCard(void)
{
#ifdef __LP64__
    IOMapper *mapper = IOMapper::copyMapperForDevice(card);
#else
    IOMapper *mapper = 0;       /* 10.5 has one for all devices, which IODMACommand takes by itself */
#endif
    IODMACommand::Segment64 piece;
    UInt64 done = 0;
    UInt32 count = 1;

    page = IOBufferMemoryDescriptor::withOptions(kIODirectionInOut | kIOMemoryPhysicallyContiguous, PAGE_SIZE, PAGE_SIZE);
    pageForDevice = IODMACommand::withSpecification(kIODMACommandOutputHost64, BUS_BITS, PAGE_SIZE, IODMACommand::kMapped, 0,
                                                    PAGE_SIZE, mapper);
    if (mapper)
        mapper->release();
    if (!page || !pageForDevice || pageForDevice->setMemoryDescriptor(page) != kIOReturnSuccess ||
        pageForDevice->genIOVMSegments(&done, &piece, &count) != kIOReturnSuccess || count != 1 || piece.fLength != PAGE_SIZE) {
        say("ERROR: there is no page of memory that the card can reach");
        return false;
    }
    bzero(page->getBytesNoCopy(), PAGE_SIZE);
    library.dummy_page_addr = piece.fIOVMAddr;
    say("a page of the computer's memory is at 0x%llx for the card", (unsigned long long)piece.fIOVMAddr);
    card->setBusMasterEnable(true);
    return true;
}

/* the modes of the monitor that can be set, and the memory they need; false when there is none */
bool org_106power_RadeonOland::findModes(void)
{
    struct frb_mode *own;
    UInt32 bytes, most;
    int count, i, first = -1;

    own = (struct frb_mode *)IOMalloc(MODES_MOST * sizeof(*own));
    if (!own)
        return false;
    /* the screen begins behind the picture a firmware left, so that both stand; the cursor's picture follows it */
    screen = (library.gmc.stolen_vga_size + MEGABYTE - 1) & ~(MEGABYTE - 1);
    most = library.layout.reserved_start - CURSOR_BYTES - PAGE_SIZE;
    count = monitor->edid_len < EDID_BLOCK ? 0 : frb_edid_modes(monitor->edid, monitor->edid_len, own, MODES_MOST, &first);
    if (count <= 0) {
        say("the monitor names no mode: 1024x768 at 60 Hz is tried");
        for (i = 0, count = 0; i < (int)frb_dmt_mode_count && !count; i++)
            if (frb_dmt_modes[i].hdisplay == 1024 && frb_dmt_modes[i].vdisplay == 768 && frb_mode_hz(&frb_dmt_modes[i]) == 60)
                own[count++] = frb_dmt_modes[i];
        first = 0;
    }
    modes = preferred = screenBytes = 0;
    for (i = 0; i < count; i++) {
        bytes = bytesPerRow(&own[i]) * own[i].vdisplay;
        if (!frb_display_mode_valid(monitor, &own[i], 0) || screen + bytes > most) {
            say("mode %ux%u at %u Hz is left out: more than the link or the card's memory carries", own[i].hdisplay,
                own[i].vdisplay, frb_mode_hz(&own[i]));
            continue;
        }
        if (i == first)
            preferred = modes;
        list[modes++] = own[i];
        screenBytes = max(screenBytes, bytes);
    }
    IOFree(own, MODES_MOST * sizeof(*own));
    screenBytes = round_page_32(screenBytes);
    cursor = screen + screenBytes;
    return modes != 0;
}

/* the screen black, or in eight coloured bars that show by themselves whether the colours are in their places */
void org_106power_RadeonOland::fill(bool bars)
{
    static const UInt32 colours[8] = { 0xffffff, 0xffff00, 0x00ffff, 0x00ff00, 0xff00ff, 0xff0000, 0x0000ff, 0x000000 };
    const struct frb_mode *mode = &list[current];
    volatile UInt32 *row = (volatile UInt32 *)(library.aper + screen);
    UInt32 x, y;

    for (y = 0; y < mode->vdisplay; y++, row += bytesPerRow(mode) / 4)
        for (x = 0; x < mode->hdisplay; x++)
            row[x] = bars ? colours[x * 8 / mode->hdisplay] : 0;
    OSSynchronizeIO();
}

bool org_106power_RadeonOland::setMode(UInt32 index)
{
    int result;

    IOLockLock(lock);
    result = frb_display_set_mode(&library, library.display, monitor, &list[index], screen,
                                  frb_display_align_pitch(list[index].hdisplay, 32), 32, 0);
    if (!result)
        current = index;
    else
        say("ERROR: mode %ux%u is not set: %d", list[index].hdisplay, list[index].vdisplay, result);
    IOLockUnlock(lock);
    return !result;
}

/* bars: the picture has coloured bars, for a start that ends here */
bool org_106power_RadeonOland::startDisplay(bool bars)
{
    struct frb_display *display;
    int result, i;

    if (!pageForCard())
        return false;
    result = frb_device_init(&library, FRB_STAGE_GMC);
    if (!result) {
        library.stage_done = FRB_STAGE_SMU;     /* the power management's: the display does without it */
        result = frb_device_init(&library, FRB_STAGE_DCE);
    }
    if (result) {
        say("ERROR: stage 3 failed: %d", result);
        return false;
    }
    display = library.display;
    for (i = 0; i < display->num_connectors && !monitor; i++)
        if (display->conn[i].dpcd[0])
            monitor = &display->conn[i];
    if (!monitor) {
        say("no monitor answers on DisplayPort");
        return false;
    }
    if (!findModes()) {
        say("ERROR: the monitor has no mode that this card can set");
        return false;
    }
    current = preferred;
    fill(bars);
    return setMode(preferred);
}

/* ---- stage 4: what the system asks for ------------------------------------------------------------------------------------ */

IODeviceMemory *org_106power_RadeonOland::screenMemory(void)
{
    return IODeviceMemory::withSubRange(card->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0), screen, screenBytes);
}

const UInt8 *org_106power_RadeonOland::edid(UInt32 *length)
{
    *length = monitor->edid_len;
    return monitor->edid;
}

void org_106power_RadeonOland::setRamps(const UInt16 ramps[3][256])
{
    IOLockLock(lock);
    frb_display_set_gamma(&library, library.display, ramps[0], ramps[1], ramps[2]);
    IOLockUnlock(lock);
}

/* its pixels, the colours multiplied by the opacity already; no picture: none is shown */
bool org_106power_RadeonOland::setCursor(const UInt32 *picture, UInt32 width, UInt32 height)
{
    UInt32 x, y;
    int result;

    if (width > CURSOR_SIDE || height > CURSOR_SIDE)
        return false;
    IOLockLock(lock);
    if (picture) {
        for (y = 0; y < CURSOR_SIDE; y++)
            for (x = 0; x < CURSOR_SIDE; x++)
                frb_vram_write32(&library, cursor + (y * CURSOR_SIDE + x) * 4,
                                 x < width && y < height ? picture[y * width + x] : 0);
        OSSynchronizeIO();
    }
    result = frb_display_cursor_set(&library, library.display, picture ? cursor : ~0u, CURSOR_SIDE, CURSOR_SIDE);
    IOLockUnlock(lock);
    return !result;
}

void org_106power_RadeonOland::moveCursor(SInt32 x, SInt32 y, bool visible)
{
    IOLockLock(lock);
    frb_display_cursor_move(&library, library.display, x, y, visible);
    IOLockUnlock(lock);
}

/* the display the firmware set up, which it marks in its tree; with none the kernel writes its text where nobody sees it */
static IORegistryEntry *firmwaresDisplay(void)
{
    IORegistryIterator *all = IORegistryIterator::iterateOver(gIODTPlane, kIORegistryIterateRecursively);
    IORegistryEntry *entry = 0;

    while (all && (entry = all->getNextObject()) && !entry->getProperty("AAPL,boot-display"))
        ;
    if (all)
        all->release();
    return entry;
}

/* The kernel's text comes here unless another card has it. IOFramebuffer would hand the screen over only when the window server
   opens it. */
void org_106power_RadeonOland::giveConsole(void)
{
    IORegistryEntry *before = firmwaresDisplay();
    const struct frb_mode *mode = &list[current];
    PE_Video video;

    if (before && before != card) {
        say("the kernel's text stays on the display %s", before->getName());
        return;
    }
    bzero(&video, sizeof(video));
    video.v_baseAddr = (unsigned long)(library.aper + screen);
    video.v_rowBytes = bytesPerRow(mode);
    video.v_width = mode->hdisplay;
    video.v_height = mode->vdisplay;
    video.v_depth = 32;
    video.v_display = 1;
    strlcpy(video.v_pixelFormat, "PPPPPPPP", sizeof(video.v_pixelFormat));
    getPlatform()->setConsoleInfo(&video, kPEReleaseScreen);
    getPlatform()->setConsoleInfo(&video, kPEEnableScreen);
    getPlatform()->setConsoleInfo(0, kPEAcquireScreen);
    say("the kernel's text is on this display");
}

/* The screen is a client of the PCI device itself, as other displays are: programs look for the card right above it. */
bool org_106power_RadeonOland::startScreen(void)
{
    framebuffer = org_106power_RadeonOlandFramebuffer::forCard(this);
    if (framebuffer && framebuffer->attach(card)) {
        if (framebuffer->start(card))
            return true;
        framebuffer->detach(card);
    }
    if (framebuffer)
        framebuffer->release();
    framebuffer = 0;
    say("ERROR: the system does not take the screen");
    return false;
}

/* ---- the driver ---------------------------------------------------------------------------------------------------------- */

void org_106power_RadeonOland::publish(void)
{
    setProperty("Stage", stage, 32);
    if (log)
        setProperty("Log", log);
    if (trouble)
        setProperty("ROM Error", trouble);
    if (library.trace)
        setProperty("Registers", library.trace, library.trace_len * sizeof(library.trace[0]));
}

bool org_106power_RadeonOland::start(IOService *provider)
{
    int wanted = setting(this, "Stage", "oland_stage", kStageLast), result;

    card = OSDynamicCast(IOPCIDevice, provider);
    if (!card || !super::start(provider))
        return false;
    log = (char *)IOMalloc(LOG_ROOM);
    if (log)
        log[0] = 0;
    lock = IOLockAlloc();
    if (!log || !lock) {
        letGo();
        super::stop(provider);
        return false;
    }

    bzero(&os, sizeof(os));
    os.cookie = this;
    os.mmio_read32 = os_mmio_read32;
    os.mmio_write32 = os_mmio_write32;
    os.cfg_read32 = os_cfg_read32;
    os.cfg_write32 = os_cfg_write32;
    os.delay_us = os_delay_us;
    os.time_ms = os_time_ms;
    os.alloc = os_alloc;
    os.free = os_free;
    os.firmware = os_firmware;
    os.log = os_log;

    bzero(&library, sizeof(library));
    library.os = &os;
    library.vendor = card->configRead16(kIOPCIConfigVendorID);
    library.device = card->configRead16(kIOPCIConfigDeviceID);
    library.revision = card->configRead8(kIOPCIConfigRevisionID);
    library.subsys_vendor = card->configRead16(kIOPCIConfigSubSystemVendorID);
    library.subsys_device = card->configRead16(kIOPCIConfigSubSystemID);
    library.asic_type = frb_asic_type_of_rev(library.device, library.revision);
    library.funcs = frb_asic_funcs_of(library.asic_type);
    library.num_crtc = library.funcs ? library.funcs->num_crtc : 0;
    frb_asic_untested_row(&library);        /* no card of this chip is among those Firebrand knows by name */
    say("%04x:%04x revision %02x, subsystem %04x:%04x: %s", library.vendor, library.device, library.revision,
        library.subsys_vendor, library.subsys_device, frb_asic_name(library.asic_type));
    if (library.asic_type != CHIP_OLAND || !mapBars()) {
        letGo();
        super::stop(provider);
        return false;
    }
    stage = kStageBars;
    say("stage 1 is done");

    if (wanted >= kStagePosted && loadImage()) {
        if (setting(this, "Trace", "oland_trace", 0)) {
            library.trace = (struct frb_trace_ent *)IOMalloc(TRACE_MOST * sizeof(library.trace[0]));
            library.trace_cap = TRACE_MOST;
        }
        say("the ROM: %lu bytes, checksum right, list of command tables at 0x%04x, of data tables at 0x%04x",
            (unsigned long)imageLength, (unsigned)library.atom->cmd_table, (unsigned)library.atom->data_table);
        frb_trace_start(&library);
        library.funcs->early_init(&library);
        frb_device_survey(&library);
        if (setting(this, "Post", "oland_post", 1)) {
            result = frb_device_init(&library, FRB_STAGE_POST);
            if (!result) {
                stage = kStagePosted;
                say("stage 2 is done: %u MB of memory", (unsigned)library.funcs->get_config_memsize(&library));
            } else {
                say("ERROR: stage 2 failed: %d", result);
            }
        } else {
            say("stage 2 without the posting: the card is as it was");
        }
        if (stage == kStagePosted && wanted >= kStageMode && startDisplay(wanted == kStageMode)) {
            stage = kStageMode;
            say("stage 3 is done: %ux%u at %u Hz, the screen at 0x%x of the card's memory", list[current].hdisplay,
                list[current].vdisplay, frb_mode_hz(&list[current]), (unsigned)screen);
        }
        frb_trace_stop(&library);
        if (stage == kStageMode && wanted >= kStageScreen) {
            giveConsole();
            if (startScreen()) {
                stage = kStageScreen;
                say("stage 4 is done: %u modes", (unsigned)modes);
            }
        }
    }
    publish();
    if (library.trace)
        IOFree(library.trace, TRACE_MOST * sizeof(library.trace[0]));
    library.trace = 0;
    registerService();
    return true;
}

void org_106power_RadeonOland::letGo(void)
{
    if (library.display)
        frb_display_fini(&library);
    monitor = 0;
    dropImage();
    if (pageForDevice) {
        card->setBusMasterEnable(false);
        pageForDevice->clearMemoryDescriptor();
        pageForDevice->release();
    }
    if (page)
        page->release();
    pageForDevice = 0;
    page = 0;
    if (apertureMap)
        apertureMap->release();
    if (registerMap)
        registerMap->release();
    apertureMap = registerMap = 0;
    registers = 0;
    if (log)
        IOFree(log, LOG_ROOM);
    log = 0;
    if (lock)
        IOLockFree(lock);
    lock = 0;
}

/* the kernel's text and the window server draw into the card's memory and are told of nothing: it stays until the machine is off */
bool org_106power_RadeonOland::terminate(IOOptionBits options)
{
    return framebuffer ? false : super::terminate(options);
}

void org_106power_RadeonOland::stop(IOService *provider)
{
    letGo();
    super::stop(provider);
}
