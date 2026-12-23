/*
 * Range allocator for video memory and for the card's page-table window: the region as a list of blocks in address order,
 * used and free; first fit.
 *
 * Taken from Firebrand (https://github.com/jbettcher-wg/firebrand, commit 8e912467f52328e5f64fee481fbf0699e4f454b1), shared/frb_mem.c, and reduced to
 * what this driver calls.
 * Copyright (c) 2026 kouta-kun and Claude
 * SPDX-License-Identifier: MIT
 */
#ifndef ACCEL_HEAP_H
#define ACCEL_HEAP_H

#include <IOKit/IOTypes.h>

struct AccelHeapBlock;

class AccelHeap
{
public:
	bool setUp(UInt64 base, UInt64 size);
	void tearDown();
	/* align is a power of two; false when no free block holds it */
	bool allocate(UInt64 size, UInt64 align, UInt64 *offset);
	void release(UInt64 offset);
	UInt64 available(UInt64 *largest) const;

private:
	struct AccelHeapBlock *fHead;
};

#endif
