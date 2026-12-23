/*
 * Surfaces: a window's picture in video memory, known by its window number to every program that opens it, and the connection of
 * IOAccelSurfaceConnect.h (client type 0) by which IOKit's IOAccelSurface calls reach it.
 *
 * After Firebrand's FirebrandSurface (https://github.com/jbettcher-wg/firebrand, commit 8e912467f523; Copyright (c) 2026 Jordan
 * Bettcher, MIT; parts Copyright (c) 2026 kouta-kun and Claude, MIT) for the order and the arguments of the calls.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ACCEL_SURFACE_H
#define ACCEL_SURFACE_H

#include <IOKit/IOUserClient.h>
#include <IOKit/graphics/IOAccelSurfaceConnect.h>

#include "Accel.h"

/* one for a window number, whoever opened it; kept in the accelerator's list and guarded by its surface lock */
class org_106power_AccelSurface : public OSObject
{
	OSDeclareDefaultStructors(org_106power_AccelSurface)
public:
	virtual bool init() { return OSObject::init(); }
	virtual void free();

	SInt32 window;
	UInt32 users;			/* connections */
	org_106power_AccelBuffer *store;
	AccelPixels pixels;		/* of the store */
	UInt32 width, height;
	SInt32 screenX, screenY;	/* where its first pixel is shown */
	AccelRect *visible;		/* on the screen; none is asked of the program as all of the surface */
	UInt32 visibleCount;
	task_t opener;			/* tasks are only compared here */
	bool drawn;			/* another program has had the store */
	task_t backingTask;		/* whose memory holds the backing, a second picture beside the store */
	UInt64 backing;
	UInt32 backingPitch;
	bool backingStale;
	org_106power_AccelSurface *next;
};

class org_106power_AccelSurfaceClient : public IOUserClient
{
	OSDeclareDefaultStructors(org_106power_AccelSurfaceClient)
public:
	virtual bool initWithTask(task_t task, void *security, UInt32 type);
	virtual bool start(IOService *provider);
	virtual void stop(IOService *provider);
	virtual void free();
	virtual IOReturn clientClose();
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments, IOExternalMethodDispatch *dispatch,
		OSObject *target, void *reference);

private:
	void release();
	void dropMap();
	IOReturn lock(IOExternalMethodArguments *a, bool write);
	IOReturn shape(IOExternalMethodArguments *a, const IOAccelDeviceRegion *region, UInt32 bytes, bool backed);
	IOReturn read(IOExternalMethodArguments *a);
	IOReturn control(IOExternalMethodArguments *a);
	void dropBacking();
	IOReturn takeBacking(UInt64 address, UInt64 pitch, UInt64 length, const IOAccelDeviceRegion *region, bool stale);
	IOReturn sync(bool toBacking);

	org_106power_Accel *fAccel;
	task_t fTask;
	IOLock *fLock;
	org_106power_AccelSurface *fSurface;
	org_106power_AccelBuffer *fMapped;	/* the store fMap shows, kept as long as it is mapped */
	IOMemoryMap *fMap;

	/* the backing: the window server's own picture of a window, wired, and what the card copies through */
	IOMemoryDescriptor *fBacking;
	IOMemoryMap *fBackingMap;
	org_106power_AccelBuffer *fBetween;
	IOMemoryMap *fBetweenMap;
	UInt64 fBackingAddress;
	UInt32 fBackingPitch, fBackingWidth, fBackingHeight;
	bool fStale;		/* the store is newer, and the backing not worth copying */
	bool fFetched;		/* the backing holds what the store did; nothing went up since */
};

#endif
