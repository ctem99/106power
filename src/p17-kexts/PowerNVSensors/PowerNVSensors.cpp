/*
 * PowerNVSensors: the machine's sensors and service indicators, read through OPAL for whoever asks.
 *
 * It sits on the node /powernv,opal of the device tree, where the firmware layer has OPAL's nodes sensors and leds as skiboot made
 * them (core/sensor.c, hw/dts.c, hw/fsp/fsp-sensor.c, hw/fsp/fsp-leds.c), with "opal," before their names. Nothing is read before a
 * program asks, and nothing again by itself. A program sets one of two properties of this entry, IORegistryEntrySetCFProperty, and
 * finds the answer in the entry:
 *   Sensor      a number: sensor-data, sensor-status or sensor-id of a node below sensors. The value comes under Sensors, by the number
 *               in hex, 0x00800020, as OPAL gives it: degrees Celsius, revolutions a minute, watts
 *   Indicator   a location code: the name of a node below leds. The state comes under Indicators, by the location code: Identify,
 *               Fault and Attention, those the place has, true when it is lit
 * The status of the call says how it went; a sensor that cannot be read loses its older value.
 *
 * No call waits. A POWER8 core's temperature is there at once, and so are the indicators, which OPAL holds. A service processor is asked
 * by a message, and OPAL says OPAL_ASYNC_COMPLETION: what became of it comes later, under the number of the request
 * (doc/opal-api/opal-sensor-read-88.rst, core/opal-msg.c). The call then ends with kIOReturnNotReady, and the program asks again for the
 * same sensor until the value is there, for as long as it cares to wait. The service processor has one request at a time: until its
 * answer is in, whoever asks for another of its sensors gets kIOReturnBusy. A request keeps its slot until then, for OPAL writes the
 * value whenever it comes; the other slot is for the sensors that answer at once, so a silent service processor holds up only its own.
 */
#include "PowerNVSensors.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <mach/vm_types.h>

/* skiboot include/opal-api.h */
#define OPAL_POLL_EVENTS			10
#define OPAL_CHECK_TOKEN			80
#define OPAL_CHECK_ASYNC_COMPLETION	86
#define OPAL_SENSOR_READ			88
#define OPAL_LEDS_GET_INDICATOR		114
#define OPAL_SENSOR_READ_U64		162

#define OPAL_SUCCESS				0
#define OPAL_BUSY					-2
#define OPAL_PARTIAL				-3
#define OPAL_HARDWARE				-6
#define OPAL_UNSUPPORTED			-7
#define OPAL_BUSY_EVENT				-12
#define OPAL_ASYNC_COMPLETION		-15
#define NO_CALL						-1000	/* not OPAL's: this kernel has no way to it */

#define REQUEST		0x73656e73		/* the number of slot 0's request, "sens"; no other driver has asynchronous ones */
#define PLACE		80				/* LOC_CODE_SIZE of skiboot */
#define PART		"opal,"			/* before the name of each of OPAL's nodes in this tree */
#define PAGE		4096

struct org_106power_PowerNVSensors::Page {
    volatile UInt64 value[SLOTS];		/* the sensors' */
    volatile UInt64 lit;				/* which indicators are lit */
    volatile UInt64 mask;				/* the indicators a place has */
    volatile UInt64 kinds;				/* how many kinds of them there are */
    volatile UInt64 message[9];			/* struct opal_msg: kind, eight parameters, the first the request, the second its end */
    char place[PLACE];
};

extern "C" {
extern struct pmap *kernel_pmap;
ppnum_t pmap_find_phys(struct pmap *map, addr64_t address);
}

#define AT(field)	(pageAt + offsetof(Page, field))

#define super IOService
OSDefineMetaClassAndStructors(org_106power_PowerNVSensors, IOService)

bool org_106power_PowerNVSensors::start(IOService *provider)
{
    ppnum_t number = 0;

    if (!super::start(provider))
        return false;
    lock = IOLockAlloc();
    page = (Page *)IOMallocAligned(PAGE, PAGE);
    if (page) {
        bzero((void *)page, PAGE);
        number = pmap_find_phys(kernel_pmap, (addr64_t)(vm_offset_t)page);
        pageAt = (UInt64)number << 12;
    }
    if (!lock || !number)
        return false;
    wide = call(OPAL_CHECK_TOKEN, OPAL_SENSOR_READ_U64) == 1;
    registerService();
    return true;
}

void org_106power_PowerNVSensors::free(void)
{
    if (page && !awaited[0] && !awaited[1])
        IOFreeAligned(page, PAGE);
    if (lock)
        IOLockFree(lock);
    super::free();
}

SInt64 org_106power_PowerNVSensors::call(UInt32 token, UInt64 a0, UInt64 a1, UInt64 a2, UInt64 a3)
{
    UInt64 arguments[8] = { a0, a1, a2, a3, 0, 0, 0, 0 };
    SInt64 result = NO_CALL;

    OSSynchronizeIO();
    if (((IOService *)getPlatform())->callPlatformFunction("ml_opal_call", false, (void *)(uintptr_t)token, arguments, &result, 0) != kIOReturnSuccess)
        return NO_CALL;
    OSSynchronizeIO();
    return result;
}

/* Has the request of a slot ended? Then its value is published, and *how says how it went. OPAL_POLL_EVENTS lets OPAL take what the
 * service processor sent */
bool org_106power_PowerNVSensors::answered(int slot, IOReturn *how)
{
    call(OPAL_POLL_EVENTS);
    if (call(OPAL_CHECK_ASYNC_COMPLETION, AT(message), sizeof(page->message), REQUEST + slot) != OPAL_SUCCESS)
        return false;
    *how = ended(slot, awaited[slot], (SInt64)page->message[2]);
    awaited[slot] = 0;
    return true;
}

IOReturn org_106power_PowerNVSensors::told(SInt64 result)
{
    switch (result) {
        case OPAL_SUCCESS:		return kIOReturnSuccess;
        case OPAL_BUSY:
        case OPAL_BUSY_EVENT:	return kIOReturnBusy;
        case OPAL_ASYNC_COMPLETION:	return kIOReturnNotReady;
        case OPAL_UNSUPPORTED:
        case NO_CALL:			return kIOReturnUnsupported;
        case OPAL_HARDWARE:		return kIOReturnNoDevice;
        default:				return kIOReturnIOError;
    }
}

/* The node with this name, or with this sensor, below /powernv,opal/<list>: OPAL is asked for nothing else. To be released */
IORegistryEntry *org_106power_PowerNVSensors::entry(const char *list, const char *name, UInt32 sensor)
{
    static const char *const numbers[] = { "sensor-data", "sensor-status", "sensor-id" };
    char path[16];
    IORegistryEntry *node, *found = 0, *child;
    OSIterator *all;

    snprintf(path, sizeof(path), PART "%s", list);
    node = getProvider()->childFromPath(path, gIODTPlane);
    all = node ? node->getChildIterator(gIODTPlane) : 0;

    while (all && !found && (child = OSDynamicCast(IORegistryEntry, all->getNextObject()))) {
        if (name && !strncmp(child->getName(gIODTPlane), PART, sizeof(PART) - 1) && !strcmp(child->getName(gIODTPlane) + sizeof(PART) - 1, name))
            found = child;
        for (unsigned int i = 0; !name && !found && i < sizeof(numbers) / sizeof(numbers[0]); i++) {
            OSData *data = OSDynamicCast(OSData, child->getProperty(numbers[i]));

            if (data && data->getLength() == sizeof(sensor) && *(const UInt32 *)data->getBytesNoCopy() == sensor)
                found = child;
        }
    }
    if (found)
        found->retain();
    if (all)
        all->release();
    if (node)
        node->release();
    return found;
}

/* A new dictionary in the place of the old one, which a program may be reading. No value: the name goes */
void org_106power_PowerNVSensors::publish(const char *list, const char *name, OSObject *value)
{
    OSDictionary *old = OSDynamicCast(OSDictionary, getProperty(list));
    OSDictionary *now = old ? OSDictionary::withDictionary(old, old->getCount() + 1) : OSDictionary::withCapacity(1);

    if (!now)
        return;
    if (value)
        now->setObject(name, value);
    else
        now->removeObject(name);
    setProperty(list, now);
    now->release();
}

/* What became of a sensor: its value, or no value */
IOReturn org_106power_PowerNVSensors::ended(int slot, UInt32 sensor, SInt64 result)
{
    UInt64 value = page->value[slot];
    OSNumber *number = 0;
    char name[12];

    if (result == OPAL_SUCCESS)
        number = OSNumber::withNumber(wide ? value : value >> 32, 64);		/* the older call writes four bytes */
    snprintf(name, sizeof(name), "0x%08x", (unsigned int)sensor);
    publish("Sensors", name, number);
    if (number)
        number->release();
    return told(result);
}

IOReturn org_106power_PowerNVSensors::readSensor(UInt32 sensor)
{
    IORegistryEntry *node = entry("sensors", 0, sensor);
    SInt64 result;
    IOReturn how;
    int slot, free = -1;

    if (!node)
        return kIOReturnNotFound;
    node->release();
    for (slot = 0; slot < SLOTS; slot++) {
        UInt32 was = awaited[slot];

        if (was && !answered(slot, &how)) {
            if (was == sensor)
                return kIOReturnNotReady;
            continue;
        }
        if (was == sensor)
            return how;
        free = slot;
    }
    if (free < 0)
        return kIOReturnBusy;
    page->value[free] = 0;
    result = call(wide ? OPAL_SENSOR_READ_U64 : OPAL_SENSOR_READ, sensor, REQUEST + free, AT(value) + free * sizeof(UInt64));
    if (result == OPAL_ASYNC_COMPLETION)
        awaited[free] = sensor;
    if (result == OPAL_ASYNC_COMPLETION || result == OPAL_BUSY || result == OPAL_BUSY_EVENT)
        return told(result);
    return ended(free, sensor, result);
}

IOReturn org_106power_PowerNVSensors::readIndicator(const char *place)
{
    static const char *const kinds[] = { "Identify", "Fault", "Attention" };		/* by the bit, enum OpalSlotLedType */
    const unsigned int count = sizeof(kinds) / sizeof(kinds[0]);
    IORegistryEntry *node = entry("leds", place, 0);
    OSDictionary *state = 0;
    SInt64 result;

    if (!node || strlen(place) >= PLACE) {
        if (node)
            node->release();
        return kIOReturnNotFound;
    }
    node->release();
    strlcpy(page->place, place, PLACE);
    page->mask = 0;
    page->lit = 0;
    page->kinds = count;
    result = call(OPAL_LEDS_GET_INDICATOR, AT(place), AT(mask), AT(lit), AT(kinds));
    if (result == OPAL_PARTIAL)			/* OPAL knows fewer kinds */
        result = OPAL_SUCCESS;
    if (result == OPAL_SUCCESS && (state = OSDictionary::withCapacity(count)))
        for (unsigned int i = 0; i < count; i++)
            if (page->mask >> i & 1)
                state->setObject(kinds[i], page->lit >> i & 1 ? kOSBooleanTrue : kOSBooleanFalse);
    publish("Indicators", place, state);
    if (state)
        state->release();
    return told(result);
}

IOReturn org_106power_PowerNVSensors::setProperties(OSObject *properties)
{
    OSDictionary *asked = OSDynamicCast(OSDictionary, properties);
    OSNumber *sensor = asked ? OSDynamicCast(OSNumber, asked->getObject("Sensor")) : 0;
    OSString *place = asked ? OSDynamicCast(OSString, asked->getObject("Indicator")) : 0;
    IOReturn result = kIOReturnBadArgument;

    if (!sensor == !place)
        return kIOReturnBadArgument;
    IOLockLock(lock);
    if (sensor)
        result = readSensor(sensor->unsigned32BitValue());
    else
        result = readIndicator(place->getCStringNoCopy());
    IOLockUnlock(lock);
    return result;
}
