/*
 * What a program asks of the accelerator (service class org_106power_Accel, user client type kAccelClientType) by
 * IOConnectCallMethod. Every number has a fixed size and every structure the same layout for 32- and 64-bit programs. A buffer is
 * known by its handle, a number of the connection's own; handle 0 is the screen where a call allows it. Words of a command
 * stream are in the processor's order.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef ACCEL_USER_H
#define ACCEL_USER_H

#include <stdint.h>

#define kAccelServiceClass	"org_106power_Accel"

enum {
	kAccelClientType = 0x31303670,	/* '106p'; type 0 (kIOAccelSurfaceClientType) is a surface of IOAccelSurfaceConnect.h */
	kAccelUserVersion = 2
};

/* selectors: scalars in, structure in -> scalars out, structure out */
enum {
	kAccelGetInfo,		/* -> struct AccelUserInfo */
	kAccelAllocate,		/* domain, bytes, alignment -> handle, the card's address, bytes */
	kAccelFree,		/* handle; its place stays taken until the card is done with it, a mapping goes at once */
	kAccelMap,		/* handle -> address in the caller, bytes; the same one when asked again */
	kAccelSubmit,		/* struct AccelUserSubmit, relocations, words -> fence */
	kAccelWait,		/* fence, milliseconds -> the newest fence that has passed; kIOReturnTimeout */
	kAccelBusy,		/* handle -> 1 while the card may use it, the fence */
	kAccelRefusal,		/* -> the word where this connection's last stream was refused; text of 64 bytes */
	kAccelFill,		/* struct AccelUserFill, rectangles -> fence */
	kAccelCopy,		/* struct AccelUserCopy, rectangles -> fence */
	kAccelSurfaceBuffer,	/* a surface's window number -> struct AccelUserSurface; a handle to be freed */
	kAccelScreenBuffer,	/* -> struct AccelUserSurface of the screen as it is scanned out; a handle to be freed */
	kAccelSurfacePlace,	/* a surface's window number -> struct AccelUserPlace: where it is seen, and its backing */
	kAccelSelectors
};

/*
 * Domains. Mapped video memory shows pixels of 32 bits as the processor's own words. System memory is not turned: the card reads
 * and writes its words there with the least significant byte first. The words of a stream are the processor's own.
 */
enum {
	kAccelUserVideo = 1,
	kAccelUserSystem = 2
};

struct AccelUserInfo {
	uint32_t version;
	uint32_t fence;			/* the newest asked for */
	uint32_t passed;		/* the newest that came back */
	uint32_t maxWords;		/* of one stream */
	uint64_t videoBase, videoSize, videoFree;
	uint64_t windowSize;		/* what a processor can map of video memory, from its start */
	uint64_t systemBase, systemSize, systemFree;
	uint64_t screenAddress;
	uint32_t screenWidth, screenHeight, screenPitch, screenBytes;	/* 0 without a screen */
	char chip[32];
};

/* A relocation packet's word in the stream is four times the number of its buffer here. */
struct AccelUserBuffer {
	uint32_t handle;
	uint32_t use;			/* 0; kept for the domains read and written */
};

struct AccelUserSubmit {
	uint32_t version;
	uint32_t flags;			/* 0 */
	uint32_t buffers;		/* struct AccelUserBuffer that follow */
	uint32_t words;			/* uint32_t that follow them */
};

struct AccelUserRect {
	uint32_t x, y, width, height;
};

/* pixels: with handle 0 the screen, and the other fields 0 */
struct AccelUserPixels {
	uint32_t handle;
	uint32_t pitch;			/* bytes, a multiple of 64 */
	uint32_t bytes;			/* a pixel's: 1, 2 or 4 */
	uint32_t zero;
	uint64_t offset;		/* in the buffer, a multiple of 1024 */
};

struct AccelUserFill {
	struct AccelUserPixels to;
	uint32_t value;
	uint32_t count;			/* struct AccelUserRect that follow, at most 128 */
};

/* the rectangles are the target's; each one's source is (moveX, moveY) away. In one memory all are read before one is written. */
struct AccelUserCopy {
	struct AccelUserPixels from, to;
	int32_t moveX, moveY;
	uint32_t count;
	uint32_t zero;
};

enum { kAccelMaxRects = 128, kAccelMaxBuffers = 1024, kAccelPlaceRects = 256 };

/* the window server's own surface: a part of the screen, drawn on as it is scanned out; it has a place and no store */
enum { kAccelScreenSurface = 1 };

struct AccelUserSurface {
	uint32_t handle;
	uint32_t width, height, pitch, bytes;
	int32_t screenX, screenY;	/* where its first pixel is shown */
	uint32_t zero;
	uint64_t address;		/* the card's, of the first pixel: the same store has the same one while a handle is kept */
};

struct AccelUserPlace {
	int32_t screenX, screenY;	/* where the surface's first pixel is shown */
	uint32_t width, height;
	uint64_t backing;		/* the picture the window server keeps in its memory beside the store; 0 for another program */
	uint32_t backingPitch;
	uint32_t backingStale;		/* the store is newer than the backing */
	uint32_t count;			/* visible rectangles on the screen: none is all of it; more than kAccelPlaceRects are not given */
	uint32_t zero;
	struct { int16_t x, y, width, height; } rects[kAccelPlaceRects];
};

#endif
