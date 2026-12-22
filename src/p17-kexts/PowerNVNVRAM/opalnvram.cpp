/*
 * The NVRAM OPAL keeps, and Mac OS X's partition in it. opalnvram.h says more.
 */
#include "opalnvram.h"
#include <mach/vm_types.h>

extern "C" {
extern struct pmap *kernel_pmap;
ppnum_t pmap_find_phys(struct pmap *map, addr64_t address);
}

#define PAGE	4096

/* The sum of the header's bytes but the checksum, each carry added at the low end (skiboot chrp_nv_cksum) */
static UInt8 checksum(const NVRAMHeader *header)
{
	const UInt8 *byte = (const UInt8 *)header;
	UInt32 sum = byte[0];

	for (UInt32 i = 2; i < sizeof(NVRAMHeader); i++) {
		sum += byte[i];
		if (sum > 0xff)
			sum -= 0xff;
	}
	return (UInt8)sum;
}

void nvramHeader(NVRAMHeader *header, UInt8 signature, UInt32 length, const char *name)
{
	bzero(header, sizeof(NVRAMHeader));
	header->signature = signature;
	header->units = (UInt16)(length / NVRAM_UNIT);
	for (int i = 0; i < NVRAM_NAME && name[i]; i++)
		header->name[i] = name[i];
	header->checksum = checksum(header);
}

bool nvramHeaderHolds(const NVRAMHeader *header)
{
	return header->units && header->checksum == checksum(header);
}

bool nvramNamed(const NVRAMHeader *header, const char *name)
{
	return !strncmp(header->name, name, NVRAM_NAME);
}

bool OPALNVRAM::init(IOPlatformExpert *expert, UInt32 bytes)
{
	ppnum_t number;

	platform = expert;
	size = bytes;
	function = OSSymbol::withCString("ml_opal_call");
	page = (UInt8 *)IOMallocAligned(PAGE, PAGE);
	if (!function || !page)
		return false;
	bzero(page, PAGE);
	number = pmap_find_phys(kernel_pmap, (addr64_t)(vm_offset_t)page);
	pageAt = (UInt64)number << 12;
	return number != 0;
}

void OPALNVRAM::free(void)
{
	if (page)
		IOFreeAligned(page, PAGE);
	if (function)
		function->release();
	page = 0;
	function = 0;
}

SInt64 OPALNVRAM::call(UInt32 token, UInt32 length, UInt32 offset)
{
	UInt64 arguments[8] = { pageAt, length, offset, 0, 0, 0, 0, 0 };
	SInt64 result = OPALNVRAM_NO_CALL;

	if (((IOService *)platform)->callPlatformFunction(function, false, (void *)token, arguments, &result, 0) != kIOReturnSuccess)
		return OPALNVRAM_NO_CALL;
	return result;
}

SInt64 OPALNVRAM::read(UInt32 offset, void *to, UInt32 length)
{
	for (UInt32 done = 0, n; done < length; done += n) {
		n = length - done < PAGE ? length - done : PAGE;
		SInt64 result = call(OPAL_READ_NVRAM, n, offset + done);
		if (result != OPAL_SUCCESS)
			return result;
		bcopy(page, (UInt8 *)to + done, n);
	}
	return OPAL_SUCCESS;
}

SInt64 OPALNVRAM::write(UInt32 offset, const void *from, UInt32 length)
{
	for (UInt32 done = 0, n; done < length; done += n) {
		n = length - done < PAGE ? length - done : PAGE;
		bcopy((const UInt8 *)from + done, page, n);
		SInt64 result = call(OPAL_WRITE_NVRAM, n, offset + done);
		if (result != OPAL_SUCCESS)
			return result;
	}
	return OPAL_SUCCESS;
}

bool OPALNVRAM::find(UInt8 signature, const char *name, UInt32 length, UInt32 *contents, UInt32 *room, const char **why)
{
	UInt32 whole = length + NVRAM_UNIT, there = 0, freeAt = 0, bytes;
	NVRAMHeader header;

	*room = 0;
	for (UInt32 at = 0; at < size; at += bytes) {
		if (read(at, &header, sizeof(header)) != OPAL_SUCCESS) {
			*why = "it cannot be read";
			return false;
		}
		bytes = (UInt32)header.units * NVRAM_UNIT;
		if (!nvramHeaderHolds(&header) || bytes > size - at) {
			*why = "its partitions do not hold";
			return false;
		}
		if (header.signature == signature && nvramNamed(&header, name)) {
			if (bytes != whole || there) {
				*why = "the partition in it is of another kind";
				return false;
			}
			there = at + NVRAM_UNIT;
		} else if (header.signature == NVRAM_FREE && nvramNamed(&header, NVRAM_FREE_NAME) && bytes >= whole && !freeAt)
			freeAt = at;
	}
	if (there) {
		*contents = there;
		return true;
	}
	/* skiboot's own is the first, so 0 is nobody's room */
	*room = freeAt;
	*why = freeAt ? "it has no partition yet" : "it has no room";
	return false;
}

bool OPALNVRAM::make(UInt8 signature, const char *name, const void *from, UInt32 length, UInt32 room)
{
	NVRAMHeader old, own, rest, is;
	UInt32 whole = length + NVRAM_UNIT, left;

	if (read(room, &old, sizeof(old)) != OPAL_SUCCESS || !nvramHeaderHolds(&old) || old.signature != NVRAM_FREE)
		return false;
	left = (UInt32)old.units * NVRAM_UNIT;
	if (left < whole)
		return false;
	left -= whole;
	/* Until the last of these writes all of it lies within the free partition, and the row holds as it was */
	if (write(room + NVRAM_UNIT, from, length) != OPAL_SUCCESS)
		return false;
	if (left) {
		nvramHeader(&rest, NVRAM_FREE, left, NVRAM_FREE_NAME);
		if (write(room + whole, &rest, sizeof(rest)) != OPAL_SUCCESS || read(room + whole, &is, sizeof(is)) != OPAL_SUCCESS
			|| bcmp(&is, &rest, sizeof(is)))
			return false;
	}
	nvramHeader(&own, signature, whole, name);
	return write(room, &own, sizeof(own)) == OPAL_SUCCESS && read(room, &is, sizeof(is)) == OPAL_SUCCESS && !bcmp(&is, &own, sizeof(is));
}
