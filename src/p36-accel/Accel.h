/*
 * The accelerator: the service that stands beside the display's frame buffer in the place of the maker's accelerator. It owns
 * a card through AccelChip.h, video memory and the window onto system memory, the buffers in them, fences, 2D and the
 * submission of commands; it knows no register.
 *
 * After Firebrand's FirebrandAccel (https://github.com/jbettcher-wg/firebrand, commit 8e912467f523; Copyright (c) 2026 Jordan
 * Bettcher, MIT), whose division it keeps: heaps, buffers that end with their fence, submission from the kernel's own memory.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ACCEL_H
#define ACCEL_H

#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/graphics/IOAccelerator.h>
#include <IOKit/graphics/IOGraphicsInterfaceTypes.h>
#include <IOKit/graphics/IOAccelSurfaceConnect.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/pci/IOPCIDevice.h>

#include "AccelChip.h"
#include "AccelHeap.h"
#include "AccelMemory.h"

enum {
	kAccelVideo = 1,	/* a buffer in video memory */
	kAccelSystem = 2	/* a buffer in system memory, seen through the page table */
};

/* a run of the card's memory with a fixed place; ends when the last reference is gone and the card is done with it */
class org_106power_AccelBuffer : public OSObject
{
	OSDeclareDefaultStructors(org_106power_AccelBuffer)
public:
	virtual bool init() { return OSObject::init(); }

	UInt32 domain;
	UInt64 offset;		/* in its heap */
	UInt64 address, size;	/* the card's */
	UInt32 fence;		/* the last one that may use it */
	UInt32 owners;		/* releaseBuffer calls until it goes */
	bool lent;		/* the screen's memory, which is in no heap */
	org_106power_AccelMemory *memory;	/* kAccelSystem */
	org_106power_AccelBuffer *next;		/* waiting for its fence */
};

class org_106power_AccelSurface;
struct AccelUserPlace;

struct AccelSurfaceShape {
	AccelPixels pixels;
	UInt32 width, height;
	SInt32 screenX, screenY;
};

class org_106power_Accel : public IOAccelerator
{
	OSDeclareDefaultStructors(org_106power_Accel)
public:
	virtual bool start(IOService *provider);
	virtual void stop(IOService *provider);
	virtual void free();
	virtual IOReturn newUserClient(task_t task, void *security, UInt32 type, IOUserClient **client);

	/* buffers */
	org_106power_AccelBuffer *allocateBuffer(UInt32 domain, UInt64 size, UInt64 align);
	void retainBuffer(org_106power_AccelBuffer *buffer);
	void releaseBuffer(org_106power_AccelBuffer *buffer);
	/* what a processor maps of a buffer: a reference for the caller, 0 when it lies outside the window */
	IOMemoryDescriptor *copyDescriptor(org_106power_AccelBuffer *buffer);

	/* 2D; the buffers, 0 for the screen, are kept until the fence */
	IOReturn fill(org_106power_AccelBuffer *to, const AccelPixels *toPixels, const AccelRect *rects, UInt32 count, UInt32 value,
		UInt32 *fence);
	/* each rectangle comes from its own place moved by (moveX, moveY); in one buffer all are read before one is written */
	IOReturn copy(org_106power_AccelBuffer *from, const AccelPixels *fromPixels, org_106power_AccelBuffer *to,
		const AccelPixels *toPixels, const AccelRect *rects, UInt32 count, SInt32 moveX, SInt32 moveY, UInt32 *fence);

	/* a client's commands: words is the kernel's own copy and is changed; *where and *why tell of a refusal */
	IOReturn submit(UInt32 *words, UInt32 count, org_106power_AccelBuffer **buffers, UInt32 bufferCount, UInt32 *fence,
		UInt32 *where, const char **why);

	bool passed(UInt32 fence) const { return (SInt32)(fChip->completed() - fence) >= 0; }
	/* kIOReturnTimeout after milliseconds, kIOReturnNotResponding when the card hangs */
	IOReturn wait(UInt32 fence, UInt32 milliseconds);

	/* surfaces (AccelSurface.cpp); one is open until every openSurface has its closeSurface */
	org_106power_AccelSurface *openSurface(SInt32 window, task_t task);
	void closeSurface(org_106power_AccelSurface *surface);
	IOReturn shapeSurface(org_106power_AccelSurface *surface, const IOAccelDeviceRegion *region, UInt32 bytes);
	/* the picture beside the store, for programs of its task to ask for; address 0: none */
	void backSurface(org_106power_AccelSurface *surface, task_t task, UInt64 address, UInt32 pitch, bool stale);
	/* a program other than the one that opened the surface has had its store, to draw into it */
	bool surfaceDrawn(org_106power_AccelSurface *surface);
	IOReturn surfacePlace(SInt32 window, task_t task, AccelUserPlace *place);
	IOReturn flushSurface(org_106power_AccelSurface *surface);
	/* the store with a reference for the caller, of surface or, when that is 0, of the window */
	/* `asker`: the program that is to have the store, 0 when none is */
	IOReturn copySurface(SInt32 window, org_106power_AccelSurface *surface, org_106power_AccelBuffer **store,
		AccelSurfaceShape *shape, task_t asker = 0);

	/* the screen as it is scanned out; false without one */
	bool screen(AccelPixels *pixels, UInt32 *width, UInt32 *height);
	/* its memory as a buffer, with a reference for the caller */
	IOReturn copyScreen(org_106power_AccelBuffer **store, AccelSurfaceShape *shape);

	const AccelLayout *layout() const { return fChip->layout(); }
	const char *chipName() const { return fChip->name(); }
	UInt32 completed() const { return fChip->completed(); }
	UInt32 emitted() const { return fChip->emitted(); }
	void available(UInt64 *video, UInt64 *system);
	IOFramebuffer *framebuffer() const { return fFramebuffer; }

	enum {
		kSlots = 16,
		kSlotBytes = 65536,
		kSlotWords = kSlotBytes / 4,
		/*
		 * The card hangs when no fence comes back while wait() looks so often, a millisecond or more apart. Looks and not the
		 * clock: on an emulator that is kept from running, the clock goes on without the card.
		 */
		kHungLooks = 10000,
		kUntilHung = 0xffffffff		/* as wait()'s milliseconds: until the fence is back or the card hangs */
	};

private:
	static bool displayFound(void *target, void *refCon, IOService *service);
#ifdef __LP64__
	static bool displayMatched(void *target, void *refCon, IOService *service, IONotifier *)
		{ return displayFound(target, refCon, service); }
#endif
	static IOReturn displayChanged(OSObject *self, void *ref, IOFramebuffer *framebuffer, IOIndex event, void *info);
	void readScreen();
	void announce(bool present);
	bool checkEngine();
	void reap();
	org_106power_AccelBuffer *allocateLocked(UInt32 domain, UInt64 size, UInt64 align);
	void releaseLocked(org_106power_AccelBuffer *buffer);
	void destroy(org_106power_AccelBuffer *buffer);
	IOReturn copyOne(const AccelPixels *from, const AccelPixels *to, SInt32 fromX, SInt32 fromY, const AccelRect *rect);
	IOReturn copyRegion(const AccelPixels *from, const AccelPixels *to, const AccelRect *rects, UInt32 count, SInt32 moveX,
		SInt32 moveY);
	IOReturn finishLocked(UInt32 *fence);

	IOPCIDevice *fCard;
	org_106power_AccelChip *fChip;
	IOLock *fLock;		/* the chip, the heaps and the list of buffers that wait */
	AccelHeap fVideo, fSystem;
	UInt64 fReserved;	/* video memory left to the display */
	UInt64 fWindow;		/* where in the card's memory BAR video memory is seen */
	org_106power_AccelBuffer *fWaiting;
	org_106power_AccelBuffer *fSlotBuffer, *fScratch;
	UInt32 fSlotFence[kSlots], fSlot, fRefused;
	bool fChipStarted, fHung, fStopping;

	IOLock *fSurfaceLock;	/* taken before fLock */
	org_106power_AccelSurface *fSurfaces;

	IONotifier *fDisplayNotifier, *fModeNotifier;
	IOFramebuffer *fFramebuffer;
	IOLock *fScreenLock;
	AccelPixels fScreen;
	UInt32 fScreenWidth, fScreenHeight;
};

#endif
