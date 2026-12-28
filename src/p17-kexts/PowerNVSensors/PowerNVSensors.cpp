/*
 * PowerNVSensors: the machine's sensors and service indicators, read through OPAL for whoever asks.
 *
 * It sits on the node /powernv,opal of the device tree, where the firmware layer has OPAL's nodes sensors and leds as skiboot made
 * them (core/sensor.c, hw/dts.c, hw/fsp/fsp-sensor.c, hw/fsp/fsp-leds.c). Nothing is read before a program asks, and nothing again by
 * itself. A program sets one of two properties of this entry, IORegistryEntrySetCFProperty, and finds the answer in the entry:
 *   Sensor      a number: sensor-data, sensor-status or sensor-id of a node below sensors. The value comes under Sensors, by the number
 *               in hex, 0x00800020, as OPAL gives it: degrees Celsius, revolutions a minute, watts
 *   Indicator   a location code: the name of a node below leds. The state comes under Indicators, by the location code: Identify,
 *               Fault and Attention, those the place has, true when it is lit
 * The status of the call says how it went; an answer that did not come takes the older one of that name away.
 *
 * A POWER8 core's temperature is there at once. A service processor is asked by a message, and OPAL says OPAL_ASYNC_COMPLETION: what
 * became of it comes later, under the number of the request (doc/opal-api/opal-sensor-read-88.rst, core/opal-msg.c). A request waits
 * for that WAIT times WAITS and no longer. OPAL may still write the value after that, so the page stays, and as long as the answer is
 * out every other request ends at once with kIOReturnBusy: a service processor that is silent costs a program one wait, not one for
 * each sensor. The indicators OPAL knows without asking (hw/fsp/fsp-leds.c, fsp_opal_leds_get_ind).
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
#define NO_ANSWER					-1001	/* not OPAL's: none in time */

#define REQUEST		0x73656e73		/* the number of the request, "sens"; no other driver has asynchronous ones */
#define WAIT		10				/* ms between two looks */
#define WAITS		500
#define PLACE		80				/* LOC_CODE_SIZE of skiboot */
#define PAGE		4096

struct org_106power_PowerNVSensors::Page {
    volatile UInt64 value;				/* a sensor's, or which indicators are lit */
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
    if (page && !late)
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

/* Has the request ended? Then how. OPAL_POLL_EVENTS lets OPAL take what the service processor sent */
bool org_106power_PowerNVSensors::answered(SInt64 *result)
{
    call(OPAL_POLL_EVENTS);
    if (call(OPAL_CHECK_ASYNC_COMPLETION, AT(message), sizeof(page->message), REQUEST) != OPAL_SUCCESS)
        return false;
    *result = (SInt64)page->message[2];
    return true;
}

IOReturn org_106power_PowerNVSensors::told(SInt64 result)
{
    switch (result) {
        case OPAL_SUCCESS:		return kIOReturnSuccess;
        case OPAL_BUSY:
        case OPAL_BUSY_EVENT:	return kIOReturnBusy;
        case NO_ANSWER:			return kIOReturnTimeout;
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
    IORegistryEntry *node = getProvider()->childFromPath(list, gIODTPlane), *found = 0, *child;
    OSIterator *all = node ? node->getChildIterator(gIODTPlane) : 0;

    while (all && !found && (child = OSDynamicCast(IORegistryEntry, all->getNextObject()))) {
        if (name && !strcmp(child->getName(gIODTPlane), name))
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

IOReturn org_106power_PowerNVSensors::readSensor(UInt32 sensor)
{
    IORegistryEntry *node = entry("sensors", 0, sensor);
    OSNumber *number = 0;
    SInt64 result = NO_ANSWER;
    char name[12];

    if (!node)
        return kIOReturnNotFound;
    node->release();
    if (late && !answered(&result))
        return kIOReturnBusy;
    late = false;
    result = NO_ANSWER;
    for (int i = 0; i < WAITS; i++) {
        SInt64 now = OPAL_BUSY;

        if (!late) {
            page->value = 0;
            now = call(wide ? OPAL_SENSOR_READ_U64 : OPAL_SENSOR_READ, sensor, REQUEST, AT(value));
            late = now == OPAL_ASYNC_COMPLETION;
        }
        if (late && answered(&now))
            late = false;
        if (!late && now != OPAL_BUSY && now != OPAL_BUSY_EVENT) {
            result = now;
            break;
        }
        if (!late)
            call(OPAL_POLL_EVENTS);
        IOSleep(WAIT);
    }
    if (result == OPAL_SUCCESS)
        number = OSNumber::withNumber(wide ? page->value : page->value >> 32, 64);	/* the older call writes four bytes */
    snprintf(name, sizeof(name), "0x%08x", (unsigned int)sensor);
    publish("Sensors", name, number);
    if (number)
        number->release();
    return told(result);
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
    if (late && !answered(&result))
        return kIOReturnBusy;			/* the answer goes where this one would */
    late = false;
    strlcpy(page->place, place, PLACE);
    page->mask = 0;
    page->value = 0;
    page->kinds = count;
    result = call(OPAL_LEDS_GET_INDICATOR, AT(place), AT(mask), AT(value), AT(kinds));
    if (result == OPAL_PARTIAL)			/* OPAL knows fewer kinds */
        result = OPAL_SUCCESS;
    if (result == OPAL_SUCCESS && (state = OSDictionary::withCapacity(count)))
        for (unsigned int i = 0; i < count; i++)
            if (page->mask >> i & 1)
                state->setObject(kinds[i], page->value >> i & 1 ? kOSBooleanTrue : kOSBooleanFalse);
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
