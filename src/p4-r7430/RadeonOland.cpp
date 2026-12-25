/*
 * RadeonOland: see RadeonOland.h.
 *
 * Stage 1  the card is found, and its registers (BAR 2) and the window to its memory (BAR 0) are mapped.
 * Stage 2  the ROM is read and checked, and its tables are looked up; then the card is posted: reset if a driver before this one has
 *          used it, then the ROM's program ASIC_Init, unless the card is posted already.
 * Later stages, the memory controller and a picture, are not here yet: later.c.
 *
 * Boot-args, each over the value of the same meaning in the personality:
 *   oland_stage=0..2   how far to go (Stage); 0 leaves the card alone, which then goes to another driver
 *   oland_post=0       stage 2 only reads: the card is not posted (Post)
 *   oland_trace=1      the registry gets each access to a register up to the end of the posting (Trace)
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

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/OSByteOrder.h>
#include <pexpert/pexpert.h>

#define NAME "RadeonOland: "

#define super IOService
OSDefineMetaClassAndStructors(org_106power_RadeonOland, IOService)

enum {
    kStageNone,
    kStageBars,             /* the card is found and mapped */
    kStagePosted,           /* the ROM's tables are read and the card is posted */
    kStageLast = kStagePosted
};

#define APERTURE_MOST   (256u << 20)    /* what of BAR 0 is mapped, as in Firebrand: enough for the picture and what the driver keeps */
#define ROM_OPEN        1               /* bit 0 of the ROM's BAR */
#define IMAGE_ROOM      0x10000         /* the tables' offsets have 16 bits: none leaves this, whatever a damaged ROM says */
#define LOG_ROOM        16384
#define TRACE_MOST      8192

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

/* no microcode before the memory controller's start */
static int os_firmware(void *, const char *, const uint8_t **, uint32_t *)
{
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
        frb_trace_stop(&library);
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
    dropImage();
    if (apertureMap)
        apertureMap->release();
    if (registerMap)
        registerMap->release();
    apertureMap = registerMap = 0;
    registers = 0;
    if (log)
        IOFree(log, LOG_ROOM);
    log = 0;
}

void org_106power_RadeonOland::stop(IOService *provider)
{
    letGo();
    super::stop(provider);
}
