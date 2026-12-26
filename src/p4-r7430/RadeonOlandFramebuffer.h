/*
 * RadeonOlandFramebuffer: the card's screen for Mac OS X, drawn by software. It hands what the system asks for to
 * org_106power_RadeonOland, which holds the card, and follows Firebrand's framebuffer
 * (kext/Firebrand/FirebrandFramebuffer.cpp).
 * Firebrand: https://github.com/jbettcher-wg/firebrand, commit 8e912467f52328e5f64fee481fbf0699e4f454b1.
 *
 * The modes are those of the monitor's EDID that the link and the card's memory can carry, all at 32 bits a pixel. The colour ramps
 * and the cursor are the display controller's. Not here yet: a monitor that comes or goes while the system runs, and putting the
 * monitor to sleep.
 *
 * Copyright (c) 2026 Jordan Bettcher
 * Copyright (c) 2026 106power
 * SPDX-License-Identifier: MIT
 */
#ifndef RADEON_OLAND_FRAMEBUFFER_H
#define RADEON_OLAND_FRAMEBUFFER_H

#include <IOKit/graphics/IOFramebuffer.h>

class org_106power_RadeonOland;

class org_106power_RadeonOlandFramebuffer : public IOFramebuffer
{
    OSDeclareDefaultStructors(org_106power_RadeonOlandFramebuffer)

public:
    static org_106power_RadeonOlandFramebuffer *forCard(org_106power_RadeonOland *card);
    virtual void free(void);
    virtual bool terminate(IOOptionBits options = 0);

    virtual IOReturn enableController(void);
    virtual IODeviceMemory *getApertureRange(IOPixelAperture aperture);
    virtual const char *getPixelFormats(void);
    virtual IOItemCount getDisplayModeCount(void);
    virtual IOReturn getDisplayModes(IODisplayModeID *all);
    virtual IOReturn getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation *info);
    virtual UInt64 getPixelFormatsForDisplayMode(IODisplayModeID mode, IOIndex depth);
    virtual IOReturn getPixelInformation(IODisplayModeID mode, IOIndex depth, IOPixelAperture aperture, IOPixelInformation *info);
    virtual IOReturn getTimingInfoForDisplayMode(IODisplayModeID mode, IOTimingInformation *info);
    virtual IOReturn getCurrentDisplayMode(IODisplayModeID *mode, IOIndex *depth);
    virtual IOReturn getStartupDisplayMode(IODisplayModeID *mode, IOIndex *depth);
    virtual IOReturn setDisplayMode(IODisplayModeID mode, IOIndex depth);
    virtual IOReturn setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data);

    virtual IOReturn getAttribute(IOSelect attribute, uintptr_t *value);
    virtual IOReturn setCursorImage(void *image);
    virtual IOReturn setCursorState(SInt32 x, SInt32 y, bool visible);

    virtual IOItemCount getConnectionCount(void);
    virtual IOReturn getAttributeForConnection(IOIndex connection, IOSelect attribute, uintptr_t *value);
    virtual IOReturn connectFlags(IOIndex connection, IODisplayModeID mode, IOOptionBits *flags);
    virtual bool hasDDCConnect(IOIndex connection);
    virtual IOReturn getDDCBlock(IOIndex connection, UInt32 number, IOSelect type, IOOptionBits options, UInt8 *data,
                                 IOByteCount *length);

private:
    org_106power_RadeonOland *oland;
    UInt32 *picture;        /* the cursor's, as the system gives it */
};

#endif
