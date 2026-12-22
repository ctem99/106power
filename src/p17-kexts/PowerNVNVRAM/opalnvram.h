/*
 * The NVRAM OPAL keeps: OPAL_READ_NVRAM and OPAL_WRITE_NVRAM (skiboot core/nvram.c), and the one partition of it that is
 * Mac OS X's.
 *
 * The NVRAM is a row of partitions, each behind a header of 16 bytes (skiboot core/nvram-format.c). skiboot makes three:
 * "ibm,skiboot" and "common", which are its own, Linux's and petitboot's, and a free one behind them. It formats the whole
 * NVRAM anew when the row does not hold at the next start, so the row must hold at any moment.
 */
#ifndef OPALNVRAM_H
#define OPALNVRAM_H

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>

/* skiboot include/opal-api.h */
#define OPAL_READ_NVRAM		7
#define OPAL_WRITE_NVRAM	8
#define OPAL_SUCCESS		0

#define OPALNVRAM_NO_CALL	-1000	/* not OPAL's: this kernel has no way to it, or the machine has none */

#define NVRAM_UNIT			16		/* the header's size, and what lengths are counted in */
#define NVRAM_FREE			0x7f
#define NVRAM_FREE_NAME		"wwwwwwwwwwww"
#define NVRAM_NAME			12

/* The header of a partition */
struct NVRAMHeader {
	UInt8 signature;
	UInt8 checksum;
	UInt16 units;			/* with the header; big-endian, as the processor */
	char name[NVRAM_NAME];	/* a shorter one ends with a 0 */
};

void nvramHeader(NVRAMHeader *header, UInt8 signature, UInt32 length, const char *name);
bool nvramHeaderHolds(const NVRAMHeader *header);
bool nvramNamed(const NVRAMHeader *header, const char *name);

class OPALNVRAM
{
private:
	IOPlatformExpert *platform;
	const OSSymbol *function;
	UInt8 *page;			/* what OPAL reads and writes, */
	UInt64 pageAt;			/* its real address */
	UInt32 size;			/* of the NVRAM */

	SInt64 call(UInt32 token, UInt32 length, UInt32 offset);

public:
	bool init(IOPlatformExpert *expert, UInt32 bytes);
	void free(void);
	/* Neither sleeps, takes a lock or allocates, for a panic is written too. One caller at a time */
	SInt64 read(UInt32 offset, void *to, UInt32 length);
	SInt64 write(UInt32 offset, const void *from, UInt32 length);
	/*
	 * Looks for the partition with this signature, name and length of contents: true and where its contents begin when it is
	 * there. False with *room where a new one can be made, 0 when there is no room or the row does not hold; *why says which.
	 */
	bool find(UInt8 signature, const char *name, UInt32 length, UInt32 *contents, UInt32 *room, const char **why);
	/* Makes it from the front of the free partition at room, with these contents; true when it reads back so */
	bool make(UInt8 signature, const char *name, const void *from, UInt32 length, UInt32 room);
};

#endif
