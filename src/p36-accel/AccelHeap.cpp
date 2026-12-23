/*
 * Range allocator (AccelHeap.h).
 *
 * Taken from Firebrand (commit 8e912467f52328e5f64fee481fbf0699e4f454b1), shared/frb_mem.c, and reduced to what this driver calls.
 * Copyright (c) 2026 kouta-kun and Claude
 * SPDX-License-Identifier: MIT
 */
#include <IOKit/IOLib.h>

#include "AccelHeap.h"

struct AccelHeapBlock {
	struct AccelHeapBlock *next;
	UInt64 start, size;
	bool used;
};

static struct AccelHeapBlock *blockNew(UInt64 start, UInt64 size, bool used)
{
	struct AccelHeapBlock *b = (struct AccelHeapBlock *)IOMalloc(sizeof(*b));

	if (b) {
		b->next = 0;
		b->start = start;
		b->size = size;
		b->used = used;
	}
	return b;
}

static void blockFree(struct AccelHeapBlock *b)
{
	IOFree(b, sizeof(*b));
}

bool AccelHeap::setUp(UInt64 base, UInt64 size)
{
	fHead = size && base + size > base ? blockNew(base, size, false) : 0;
	return fHead != 0;
}

void AccelHeap::tearDown()
{
	struct AccelHeapBlock *b, *next;

	for (b = fHead; b; b = next) {
		next = b->next;
		blockFree(b);
	}
	fHead = 0;
}

bool AccelHeap::allocate(UInt64 size, UInt64 align, UInt64 *offset)
{
	struct AccelHeapBlock *b, *allocation, *tail;
	UInt64 start, end;

	if (!size || !align || (align & (align - 1)))
		return false;
	for (b = fHead; b; b = b->next) {
		if (b->used)
			continue;
		end = b->start + b->size;
		start = (b->start + align - 1) & ~(align - 1);
		if (start < b->start || start >= end || size > end - start)
			continue;
		/* Allocate both split nodes before changing the free block. */
		allocation = start == b->start ? 0 : blockNew(start, size, true);
		if (start != b->start && !allocation)
			return false;
		tail = start + size == end ? 0 : blockNew(start + size, end - start - size, false);
		if (start + size != end && !tail) {
			if (allocation)
				blockFree(allocation);
			return false;
		}
		if (tail)
			tail->next = b->next;
		if (allocation) {
			allocation->next = tail ? tail : b->next;
			b->next = allocation;
			b->size = start - b->start;
		} else {
			b->used = true;
			b->size = size;
			if (tail)
				b->next = tail;
		}
		*offset = start;
		return true;
	}
	return false;
}

void AccelHeap::release(UInt64 offset)
{
	struct AccelHeapBlock *b, *prev = 0, *next;

	for (b = fHead; b; prev = b, b = b->next)
		if (b->used && b->start == offset)
			break;
	if (!b)
		return;
	b->used = false;
	next = b->next;
	if (next && !next->used) {
		b->size += next->size;
		b->next = next->next;
		blockFree(next);
	}
	if (prev && !prev->used) {
		prev->size += b->size;
		prev->next = b->next;
		blockFree(b);
	}
}

UInt64 AccelHeap::available(UInt64 *largest) const
{
	struct AccelHeapBlock *b;
	UInt64 total = 0, big = 0;

	for (b = fHead; b; b = b->next) {
		if (b->used)
			continue;
		total += b->size;
		if (b->size > big)
			big = b->size;
	}
	if (largest)
		*largest = big;
	return total;
}
