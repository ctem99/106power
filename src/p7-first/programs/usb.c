/* gcc: -framework IOKit -framework CoreFoundation */
/* usb [<seconds>]: waits until a keyboard on USB has its driver and the devices stay the same for 3 s, up to <seconds> (30), and says what there
 * is. First the kernel's lines about the controllers, then a line for each device: "usb: <vendor>:<product> <speed> speed at <place>, <n>
 * interfaces, <k> with a driver: <name>", then how many keyboards and pointing devices there are. Reads the I/O Registry and the kernel's
 * messages, sends nothing to a device. Exits 0 with a keyboard, 1 without. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>

extern int proc_kmsgbuf(void *, unsigned);

static long number(io_registry_entry_t entry, CFStringRef key)
{
	CFTypeRef value = IORegistryEntryCreateCFProperty(entry, key, 0, 0);
	long n = -1;

	if (value && CFGetTypeID(value) == CFNumberGetTypeID())
		CFNumberGetValue(value, kCFNumberLongType, &n);
	if (value)
		CFRelease(value);
	return n;
}

static int count(const char *class)
{
	io_iterator_t all;
	io_object_t one;
	int n = 0;

	if (IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching(class), &all))
		return 0;
	for (; (one = IOIteratorNext(all)); n++)
		IOObjectRelease(one);
	IOObjectRelease(all);
	return n;
}

static void devices(void)
{
	static const char *const speeds[] = { "low", "full", "high", "super" };
	io_iterator_t all, below;
	io_object_t one, face, driver;

	if (IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching("IOUSBDevice"), &all))
		return;
	for (; (one = IOIteratorNext(all)); IOObjectRelease(one)) {
		io_name_t name = "";
		long speed = number(one, CFSTR("Device Speed"));
		int faces = 0, driven = 0;

		IORegistryEntryGetName(one, name);
		if (!IORegistryEntryGetChildIterator(one, kIOServicePlane, &below)) {
			for (; (face = IOIteratorNext(below)); IOObjectRelease(face))
				if (IOObjectConformsTo(face, "IOUSBInterface")) {
					faces++;
					if (!IORegistryEntryGetChildEntry(face, kIOServicePlane, &driver)) {
						driven++;
						IOObjectRelease(driver);
					}
				}
			IOObjectRelease(below);
		}
		printf("usb: %04lx:%04lx %s speed at 0x%08lx, %d interfaces, %d with a driver: %s\n", number(one, CFSTR("idVendor")),
		       number(one, CFSTR("idProduct")), speed >= 0 && speed < 4 ? speeds[speed] : "unknown", number(one, CFSTR("locationID")),
		       faces, driven, name);
	}
	IOObjectRelease(all);
}

int main(int argc, char **argv)
{
	static char messages[1 << 20];
	int left = argc > 1 ? atoi(argv[1]) : 30, was = -1, same = 0, n, keyboards;
	char *line, *next = messages;

	for (; left > 0 && same < 3; left--, sleep(1)) {
		n = count("IOUSBDevice") * 100 + count("IOUSBHIDDriver");
		same = n == was && count("IOHIDKeyboard") ? same + 1 : 0;
		was = n;
	}
	n = proc_kmsgbuf(messages, sizeof(messages) - 1);
	messages[n > 0 ? n : 0] = 0;
	while ((line = strsep(&next, "\n")))
		if (strstr(line, "AppleUSBXHCI") || strstr(line, "USBF:"))
			printf("%s\n", line);
	devices();
	keyboards = count("IOHIDKeyboard");
	printf("usb: %d keyboards, %d pointing devices\n", keyboards, count("IOHIDPointing"));
	return !keyboards;
}
