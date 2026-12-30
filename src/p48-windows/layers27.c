#include "layers.h"
#include <CoreGraphics/CoreGraphics.h>
#include <errno.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <stdlib.h>
#include <string.h>

// QuartzCore's own names, which no header declares; the arguments are those that work with 27.2.1, for the observers
// those that SkyLight 27.2.1 gives (WS::CA::TrackContext).
extern int CARenderServerRegister(const char *name);
extern int CARenderServerStart(void);
extern void *CARenderContextById(uint32_t id);
extern uint32_t CARenderContextGetId(void *context);
extern uint32_t CARenderContextGetCommitSeed(void *context);
extern void CARenderRelease(void *object);
extern void CARenderNotificationAddObserver(int kind, void *context, void (*call)(void *context, void *info, void *more), void *info);
extern void *CARenderUpdateBegin(void *memory, size_t size, double time, const void *stamp, uint32_t flags, const CGRect *bounds);
extern void CARenderUpdateAddContext2(void *update, void *context);
extern void CARenderUpdateFinish(void *update);
extern void *CARenderCGNew(uint32_t flags);
extern void CARenderCGRender(void *renderer, void *update, CGContextRef to);
extern void CARenderCGDestroy(void *renderer);
extern double CACurrentMediaTime(void);

enum { CONTEXT_DID_CHANGE = 0, UPDATE_BYTES = 1 << 20 };

static void (*tell)(uint32_t tree);
static CGColorSpaceRef colours;

static void did_change(void *context, void *info, void *more)
{
	(void)info;
	(void)more;
	tell(CARenderContextGetId(context));
}

int layers_start(const char *service, void (*changed)(uint32_t tree))
{
	tell = changed;
	if (!colours)
		colours = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	return CARenderServerRegister(service) && CARenderServerStart() ? 0 : EACCES;
}

int layers_profile(const char *icc_file)
{
	CFURLRef url = CFURLCreateFromFileSystemRepresentation(0, (const UInt8 *)icc_file, (CFIndex)strlen(icc_file), false);
	CGDataProviderRef file = url ? CGDataProviderCreateWithURL(url) : 0;
	CFDataRef bytes = file ? CGDataProviderCopyData(file) : 0;
	CGColorSpaceRef space = bytes ? CGColorSpaceCreateWithICCData(bytes) : 0;
	if (bytes)
		CFRelease(bytes);
	if (file)
		CFRelease(file);
	if (url)
		CFRelease(url);
	if (!space)
		return EINVAL;
	colours = space;
	return 0;
}

int layers_watch(uint32_t tree)
{
	void *context = CARenderContextById(tree);
	if (!context)
		return ENOENT;
	CARenderNotificationAddObserver(CONTEXT_DID_CHANGE, context, did_change, 0);
	CARenderRelease(context);
	return 0;
}

uint32_t layers_seed(uint32_t tree)
{
	void *context = CARenderContextById(tree);
	uint32_t seed = context ? CARenderContextGetCommitSeed(context) : 0;
	if (context)
		CARenderRelease(context);
	return seed;
}

int layers_draw(uint32_t tree, int width, int height, uint32_t *points)
{
	void *context = CARenderContextById(tree);
	if (!context)
		return ENOENT;
	int error = ENOMEM;
	CGRect bounds = CGRectMake(0, 0, width, height);
	void *memory = calloc(1, UPDATE_BYTES);
	CGContextRef to = CGBitmapContextCreate(points, (size_t)width, (size_t)height, 8, 4 * (size_t)width, colours,
		kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
	if (memory && to) {
		void *update = CARenderUpdateBegin(memory, UPDATE_BYTES, CACurrentMediaTime(), 0, 0, &bounds);
		CARenderUpdateAddContext2(update, context);
		void *renderer = CARenderCGNew(0);
		CARenderCGRender(renderer, update, to);
		CARenderCGDestroy(renderer);
		CGContextFlush(to);
		CARenderUpdateFinish(update);
		error = 0;
	}
	if (to)
		CGContextRelease(to);
	free(memory);
	CARenderRelease(context);
	return error;
}
