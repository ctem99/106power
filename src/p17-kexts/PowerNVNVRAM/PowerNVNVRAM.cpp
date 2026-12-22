/*
 * PowerNVNVRAM: the machine's NVRAM, which OPAL keeps, as Mac OS X's.
 *
 * It sits on the device tree's /ibm,opal, with the node nvram below it, by which skiboot says that it has one (core/nvram.c;
 * the firmware layer hands it on when it is compatible with ibm,opal-nvram). The kernel takes the first 8 KB of a controller for
 * a Mac's NVRAM (xnu-1228.15.4 iokit/Kernel/IONVRAM.cpp): Open Firmware's variables, which nvram(8) shows and sets, the settings
 * of the Mac OS ROM and the last panic. OPAL's first 8 KB are skiboot's and Linux's, so the Mac's 8 KB are the contents of one
 * partition of its own, "org.106power", made from the front of the free one when it is not there. Nothing is ever written but
 * within that partition and, when it is made, the header of the free one behind it. Its signature is 0x7e: Linux, when it wants
 * room, deletes other systems' partitions of the signature 0xa0 (arch/powerpc/kernel/nvram_64.c nvram_init_os_partition).
 *
 * The NVRAM is written only where the node has the property os-may-write, which the firmware layer gives it under QEMU. On
 * another machine, without a node or without OPAL the image is kept in memory: the system starts and runs the same, without the
 * 30 seconds the kernel waits for a controller (IOStartIOKit.cpp line 68), and forgets its variables when it ends.
 *
 * The kernel writes when the system halts or restarts, and in a panic, with interrupts off: write neither sleeps nor locks.
 */
#include "PowerNVNVRAM.h"
#include <IOKit/IODeviceTreeSupport.h>

#define SIGNATURE	0x7e
#define NAME		"org.106power"

/* The Mac's partitions, by the names the kernel looks for */
#define VARIABLES		0x1000	/* Open Firmware's variables */
#define SETTINGS		0x510	/* 0x100 bytes of the Mac OS ROM's settings, 0x400 for the registry */

extern "C" boolean_t ml_set_interrupts_enabled(boolean_t enable);

#define super IONVRAMController
OSDefineMetaClassAndStructors(org_106power_PowerNVNVRAM, IONVRAMController)

/* An empty Mac NVRAM. The kernel makes the partition for a panic from the free one */
static void empty(UInt8 *image)
{
	bzero(image, IMAGE);
	nvramHeader((NVRAMHeader *)image, 0x70, VARIABLES, "common");
	nvramHeader((NVRAMHeader *)(image + VARIABLES), 0xa0, SETTINGS, "APL,MacOS75");
	nvramHeader((NVRAMHeader *)(image + VARIABLES + SETTINGS), NVRAM_FREE, IMAGE - VARIABLES - SETTINGS, NVRAM_FREE_NAME);
}

/* The kernel follows the lengths without a look at them, and must find its variables */
static bool holds(const UInt8 *image)
{
	bool variables = false, settings = false;
	UInt32 at, bytes;

	for (at = 0; at < IMAGE; at += bytes) {
		const NVRAMHeader *header = (const NVRAMHeader *)(image + at);
		bytes = (UInt32)header->units * NVRAM_UNIT;
		if (!nvramHeaderHolds(header) || bytes > IMAGE - at)
			return false;
		variables |= nvramNamed(header, "common") && bytes == VARIABLES;
		settings |= nvramNamed(header, "APL,MacOS75") && bytes == SETTINGS;
	}
	return variables && settings;
}

/* Finds or makes the partition and fills the image */
void org_106power_PowerNVNVRAM::open(IOService *provider)
{
	IORegistryEntry *node = provider->childFromPath("nvram", gIODTPlane);
	OSData *data;
	UInt32 bytes = 0, at = 0, room = 0;
	const char *why = "";
	bool may, there;

	empty(image);
	contents = 0;
	if (!node) {
		IOLog("PowerNVNVRAM: OPAL has no NVRAM; variables are kept in memory only\n");
		return;
	}
	data = OSDynamicCast(OSData, node->getProperty("#bytes"));
	if (data && data->getLength() == sizeof(bytes))
		bytes = *(const UInt32 *)data->getBytesNoCopy();
	may = node->getProperty("os-may-write") != 0;
	node->release();

	if (!nvram.init(getPlatform(), bytes) || !bytes) {
		IOLog("PowerNVNVRAM: OPAL's NVRAM cannot be used; variables are kept in memory only\n");
		return;
	}
	there = nvram.find(SIGNATURE, NAME, IMAGE, &at, &room, &why);
	if (there && nvram.read(at, kept, IMAGE) != OPAL_SUCCESS) {
		there = false;
		room = 0;
		why = "it cannot be read";
	}
	if (there) {
		if (holds(kept))
			bcopy(kept, image, IMAGE);
		else
			IOLog("PowerNVNVRAM: the partition %s does not hold and is taken as empty\n", NAME);
	}
	if (!may) {
		IOLog("PowerNVNVRAM: OPAL's NVRAM is not to be written; variables are kept in memory only\n");
		return;
	}
	if (!there) {
		if (!room || !nvram.make(SIGNATURE, NAME, image, IMAGE, room)) {
			IOLog("PowerNVNVRAM: no partition in OPAL's NVRAM (%s); variables are kept in memory only\n",
				  room ? "it was not taken" : why);
			return;
		}
		at = room + NVRAM_UNIT;
		bcopy(image, kept, IMAGE);
	}
	contents = at;
	IOLog("PowerNVNVRAM: partition %s of OPAL's NVRAM %s, contents at 0x%x\n", NAME, there ? "found" : "made", (unsigned int)at);
}

bool org_106power_PowerNVNVRAM::start(IOService *provider)
{
	open(provider);
	/* it hands this controller to the platform expert, which reads the image and publishes IONVRAM */
	if (!super::start(provider))
		return false;
	setProperty("Kept", contents ? "OPAL" : "memory");
	registerService();
	return true;
}

void org_106power_PowerNVNVRAM::free(void)
{
	nvram.free();
	super::free();
}

IOReturn org_106power_PowerNVNVRAM::read(IOByteCount offset, UInt8 *buffer, IOByteCount length)
{
	if (offset > IMAGE || length > IMAGE - offset)
		return kIOReturnBadArgument;
	bcopy(image + offset, buffer, length);
	return kIOReturnSuccess;
}

IOReturn org_106power_PowerNVNVRAM::write(IOByteCount offset, UInt8 *buffer, IOByteCount length)
{
	UInt32 first = 0, end = IMAGE;
	SInt64 result;
	boolean_t on;

	if (offset > IMAGE || length > IMAGE - offset)
		return kIOReturnBadArgument;
	bcopy(buffer, image + offset, length);
	if (!contents)
		return kIOReturnSuccess;
	while (first < end && image[first] == kept[first])
		first++;
	while (end > first && image[end - 1] == kept[end - 1])
		end--;
	if (first == end)
		return kIOReturnSuccess;
	result = nvram.write(contents + first, image + first, end - first);
	if (result == OPAL_SUCCESS)
		bcopy(image + first, kept + first, end - first);

	on = ml_set_interrupts_enabled(FALSE);
	ml_set_interrupts_enabled(on);
	if (on) {		/* else a panic, which has its own text */
		if (result == OPAL_SUCCESS)
			IOLog("PowerNVNVRAM: %u bytes written\n", (unsigned int)(end - first));
		else
			IOLog("PowerNVNVRAM: OPAL's NVRAM was not written: %d\n", (int)result);
	}
	return result == OPAL_SUCCESS ? kIOReturnSuccess : kIOReturnIOError;
}
