/* gcc: -framework IOKit -framework CoreFoundation */
/* volumes: reads the first MiB of each disk and says its sha256, to be compared with what another system reads there. Opens for reading only.
 * One line a disk: "volumes: <the adapter's name or -> <BSD name> <bytes> sha256 <64 digits> of the first <n> bytes". The adapter's name of a
 * volume is the property Volume of its device (src/p17-kexts/PowerNVIPR). Memory disks have none and are left out. Exits 0 when every disk
 * was read, 1 when one was not or there is none. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <CommonCrypto/CommonDigest.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOBSD.h>
#include <IOKit/storage/IOMedia.h>

enum { MUCH = 1 << 20, PIECE = 1 << 16 };

static void text(io_registry_entry_t entry, const char *key, IOOptionBits how, char *to, size_t room)
{
	CFStringRef name = CFStringCreateWithCString(0, key, kCFStringEncodingUTF8);
	CFTypeRef value = IORegistryEntrySearchCFProperty(entry, kIOServicePlane, name, 0, how);

	strcpy(to, "-");
	if (value && CFGetTypeID(value) == CFStringGetTypeID())
		CFStringGetCString(value, to, room, kCFStringEncodingUTF8);
	if (value)
		CFRelease(value);
	CFRelease(name);
}

int main(void)
{
	static unsigned char block[PIECE];
	unsigned char sum[CC_SHA256_DIGEST_LENGTH];
	CFMutableDictionaryRef wanted = IOServiceMatching(kIOMediaClass);
	io_iterator_t all;
	io_object_t media;
	int read_ones = 0, bad = 0;

	CFDictionarySetValue(wanted, CFSTR(kIOMediaWholeKey), kCFBooleanTrue);
	if (IOServiceGetMatchingServices(kIOMasterPortDefault, wanted, &all) != KERN_SUCCESS)
		return 1;
	for (; (media = IOIteratorNext(all)); IOObjectRelease(media)) {
		char volume[64], bsd[64], path[80];
		long long size = 0;
		CFNumberRef number = IORegistryEntryCreateCFProperty(media, CFSTR(kIOMediaSizeKey), 0, 0);
		CC_SHA256_CTX c;
		int fd, i;
		long done = 0;
		ssize_t n = 0;

		text(media, "Volume", kIORegistryIterateRecursively | kIORegistryIterateParents, volume, sizeof volume);
		text(media, kIOBSDNameKey, 0, bsd, sizeof bsd);
		if (number) {
			CFNumberGetValue(number, kCFNumberLongLongType, &size);
			CFRelease(number);
		}
		snprintf(path, sizeof path, "/dev/r%s", bsd);
		fd = open(path, O_RDONLY);
		CC_SHA256_Init(&c);
		while (fd >= 0 && done < MUCH && (n = read(fd, block, sizeof block)) > 0) {
			CC_SHA256_Update(&c, block, (CC_LONG)n);
			done += n;
		}
		if (fd < 0 || n < 0 || !done) {
			printf("volumes: %s %s %lld BAD, ", volume, bsd, size), fflush(stdout);
			perror(fd < 0 ? "open" : "read");
			bad = 1;
		} else {
			CC_SHA256_Final(sum, &c);
			printf("volumes: %s %s %lld sha256 ", volume, bsd, size);
			for (i = 0; i < CC_SHA256_DIGEST_LENGTH; i++)
				printf("%02x", sum[i]);
			printf(" of the first %ld bytes\n", done);
			read_ones++;
		}
		fflush(stdout);
		if (fd >= 0)
			close(fd);
	}
	return bad || !read_ones;
}
