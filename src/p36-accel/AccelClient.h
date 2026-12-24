/*
 * A program's connection to the accelerator: the calls of AccelUser.h.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ACCEL_CLIENT_H
#define ACCEL_CLIENT_H

#include <IOKit/IOUserClient.h>

#include "Accel.h"
#include "AccelUser.h"

class org_106power_AccelClient : public IOUserClient
{
	OSDeclareDefaultStructors(org_106power_AccelClient)
public:
	virtual bool initWithTask(task_t task, void *security, UInt32 type);
	virtual bool start(IOService *provider);
	virtual void stop(IOService *provider);
	virtual void free();
	virtual IOReturn clientClose();
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments, IOExternalMethodDispatch *dispatch,
		OSObject *target, void *reference);

private:
	struct Entry {
		org_106power_AccelBuffer *buffer;
		IOMemoryMap *map;
	};
	enum { kMaxHandles = 65536 };

	void releaseAll();
	UInt32 add(org_106power_AccelBuffer *buffer);
	Entry *find(UInt32 handle);
	IOReturn pixels(const AccelUserPixels *asked, org_106power_AccelBuffer **buffer, AccelPixels *pixels, UInt64 *bytes,
		UInt32 *width, UInt32 *height);
	static bool inside(const AccelPixels *pixels, UInt64 bytes, UInt32 width, UInt32 height, SInt64 x, SInt64 y, UInt32 w, UInt32 h);

	IOReturn getInfo(IOExternalMethodArguments *a);
	IOReturn allocate(IOExternalMethodArguments *a);
	IOReturn release(IOExternalMethodArguments *a);
	IOReturn map(IOExternalMethodArguments *a);
	IOReturn submit(IOExternalMethodArguments *a);
	IOReturn wait(IOExternalMethodArguments *a);
	IOReturn busy(IOExternalMethodArguments *a);
	IOReturn refusal(IOExternalMethodArguments *a);
	IOReturn fill(IOExternalMethodArguments *a);
	IOReturn copy(IOExternalMethodArguments *a);
	IOReturn surfaceBuffer(IOExternalMethodArguments *a);
	IOReturn screenBuffer(IOExternalMethodArguments *a);
	IOReturn surfacePlace(IOExternalMethodArguments *a);
	IOReturn lend(org_106power_AccelBuffer *store, const AccelSurfaceShape *shape, AccelUserSurface *out);

	org_106power_Accel *fAccel;
	task_t fTask;
	IOLock *fLock;		/* the handles; taken before the accelerator's lock */
	Entry *fEntries;
	UInt32 fCount;
	UInt32 fRefusedAt;
	const char *fRefusedWhy;
};

#endif
