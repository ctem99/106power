/*
 * P6 firmware layer: the range of memory in which a 64-bit kernel leaves its last messages and the text of a
 * panic for the start after a restart. The kernel writes it (src/p20-xnu/patches, osfmk/ppc/kept.h, the same
 * layout); the layer keeps the range out of the free memory, shows at a start what it holds and hands it to
 * the kernel as a range in use of the kind "kept" (ranges-in-use of /chosen/powernv,memory).
 *
 * The address is fixed: right below the layer, so that a 32-bit kernel, which does not use the range, loses
 * no further bank for it; above the frame buffer in RAM and the lowest place of the kernel file (PLACE_LOW).
 * QEMU and skiboot load nothing there. skiboot's fast reboot clears it (core/mem_region.c,
 * start_mem_region_clear_unused); the mark and the sums tell.
 *
 * Two slots of one form, which the starts of a kernel take in turn. All numbers are big-endian.
 */
#ifndef P6_KEPT_H
#define P6_KEPT_H

#include <stdint.h>

#define KEPT_MARK		0x4b65707454657874UL	/* "KeptText" */
#define KEPT_VERSION		1

#define KEPT_PANIC_AT		0x1000UL	/* in a slot: the text of the panic */
#define KEPT_PANIC_ROOM		0xf000UL
#define KEPT_RING_AT		0x10000UL	/* the messages, a ring */
#define KEPT_RING_ROOM		0x40000UL
#define KEPT_SLOT_SIZE		(KEPT_RING_AT + KEPT_RING_ROOM)
#define KEPT_SLOTS		2
#define KEPT_SIZE		(KEPT_SLOTS * KEPT_SLOT_SIZE)
#define KEPT_BASE		(0x20000000UL - KEPT_SIZE)

#define KEPT_RUNS		1	/* the start has not said that it ended */
#define KEPT_PANICKED		2
#define KEPT_ENDED		3	/* by a restart or a power-off that was asked for */
#define KEPT_STATE		0xff
#define KEPT_SHOWN		0x100	/* the layer has shown the text */

struct kept_header {
	uint64_t mark;
	uint32_t version;
	uint32_t state;
	uint64_t start;		/* one more than that of the start before it */
	uint64_t seconds;	/* how long the start ran, as far as it was noted */
	uint64_t room;		/* KEPT_RING_ROOM */
	uint64_t count;		/* characters written to the ring: the next goes to count % room */
	uint64_t sum;		/* count + each byte of the ring times (2 * its place + 1) */
	uint64_t panic_length;
	uint64_t panic_sum;	/* the same of the text of the panic, with its length */
};

#endif /* P6_KEPT_H */
