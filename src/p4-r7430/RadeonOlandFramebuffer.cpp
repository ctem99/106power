/*
 * RadeonOlandFramebuffer: see RadeonOlandFramebuffer.h.
 *
 * Copyright (c) 2026 Jordan Bettcher
 * Copyright (c) 2026 106power
 * SPDX-License-Identifier: MIT
 */
#include "RadeonOlandFramebuffer.h"
#include "RadeonOland.h"

#include <IOKit/IOLib.h>

#define super IOFramebuffer
OSDefineMetaClassAndStructors(org_106power_RadeonOlandFramebuffer, IOFramebuffer)

/* a mode's number for the system is its place in the card's list, from 1 */
#define FIRST_MODE 1

org_106power_RadeonOlandFramebuffer *org_106power_RadeonOlandFramebuffer::forCard(org_106power_RadeonOland *card)
{
    org_106power_RadeonOlandFramebuffer *self = new org_106power_RadeonOlandFramebuffer;

    if (!self || !self->init()) {
        if (self)
            self->release();
        return 0;
    }
    self->oland = card;
    self->picture = (UInt32 *)IOMalloc(CURSOR_BYTES);
    return self;
}

void org_106power_RadeonOlandFramebuffer::free(void)
{
    if (picture)
        IOFree(picture, CURSOR_BYTES);
    picture = 0;
    super::free();
}

/* the family keeps what it has opened, and the kernel may write its text here: it stays until the machine is off */
bool org_106power_RadeonOlandFramebuffer::terminate(IOOptionBits)
{
    return false;
}

/* the card runs before this object is made */
IOReturn org_106power_RadeonOlandFramebuffer::enableController(void)
{
    return kIOReturnSuccess;
}

/* ---- the screen ---------------------------------------------------------------------------------------------------------- */

/* the same for all modes, as long as the largest one needs: the window server maps it once */
IODeviceMemory *org_106power_RadeonOlandFramebuffer::getApertureRange(IOPixelAperture aperture)
{
    return aperture == kIOFBSystemAperture ? oland->screenMemory() : 0;
}

const char *org_106power_RadeonOlandFramebuffer::getPixelFormats(void)
{
    static const char formats[] = IO32BitDirectPixels "\0";

    return formats;
}

/* "always 0", as the family's header has it */
UInt64 org_106power_RadeonOlandFramebuffer::getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex)
{
    return 0;
}

IOReturn org_106power_RadeonOlandFramebuffer::getPixelInformation(IODisplayModeID number, IOIndex depth, IOPixelAperture aperture,
                                                                  IOPixelInformation *info)
{
    const struct frb_mode *mode = oland->mode(number - FIRST_MODE);

    if (!mode || depth || aperture != kIOFBSystemAperture)
        return kIOReturnUnsupportedMode;
    bzero(info, sizeof(*info));
    info->bytesPerRow = oland->bytesPerRow(mode);
    info->bitsPerPixel = 32;
    info->pixelType = kIORGBDirectPixels;
    info->componentCount = 3;
    info->bitsPerComponent = 8;
    info->componentMasks[0] = 0xff0000;
    info->componentMasks[1] = 0x00ff00;
    info->componentMasks[2] = 0x0000ff;
    strlcpy(info->pixelFormat, IO32BitDirectPixels, sizeof(info->pixelFormat));
    info->activeWidth = mode->hdisplay;
    info->activeHeight = mode->vdisplay;
    return kIOReturnSuccess;
}

/* ---- modes --------------------------------------------------------------------------------------------------------------- */

IOItemCount org_106power_RadeonOlandFramebuffer::getDisplayModeCount(void)
{
    return oland->modeCount();
}

IOReturn org_106power_RadeonOlandFramebuffer::getDisplayModes(IODisplayModeID *all)
{
    UInt32 i;

    for (i = 0; i < oland->modeCount(); i++)
        all[i] = i + FIRST_MODE;
    return kIOReturnSuccess;
}

IOReturn org_106power_RadeonOlandFramebuffer::getInformationForDisplayMode(IODisplayModeID number, IODisplayModeInformation *info)
{
    const struct frb_mode *mode = oland->mode(number - FIRST_MODE);

    if (!mode)
        return kIOReturnUnsupportedMode;
    bzero(info, sizeof(*info));
    info->nominalWidth = mode->hdisplay;
    info->nominalHeight = mode->vdisplay;
    info->refreshRate = (IOFixed1616)((((UInt64)mode->clock * 1000) << 16) / ((UInt64)mode->htotal * mode->vtotal));
    info->maxDepthIndex = 0;
    connectFlags(0, number, &info->flags);
    return kIOReturnSuccess;
}

IOReturn org_106power_RadeonOlandFramebuffer::getTimingInfoForDisplayMode(IODisplayModeID number, IOTimingInformation *info)
{
    const struct frb_mode *mode = oland->mode(number - FIRST_MODE);
    IODetailedTimingInformationV2 *timing = &info->detailedInfo.v2;

    if (!mode)
        return kIOReturnUnsupportedMode;
    bzero(info, sizeof(*info));
    info->appleTimingID = kIOTimingIDInvalid;
    info->flags = kIODetailedTimingValid;
    timing->signalConfig = kIODigitalSignal;
    timing->pixelClock = timing->minPixelClock = timing->maxPixelClock = (UInt64)mode->clock * 1000;
    timing->horizontalActive = mode->hdisplay;
    timing->horizontalBlanking = mode->htotal - mode->hdisplay;
    timing->horizontalSyncOffset = mode->hsync_start - mode->hdisplay;
    timing->horizontalSyncPulseWidth = mode->hsync_end - mode->hsync_start;
    timing->verticalActive = mode->vdisplay;
    timing->verticalBlanking = mode->vtotal - mode->vdisplay;
    timing->verticalSyncOffset = mode->vsync_start - mode->vdisplay;
    timing->verticalSyncPulseWidth = mode->vsync_end - mode->vsync_start;
    timing->horizontalSyncConfig = mode->flags & FRB_MODE_NHSYNC ? 0 : kIOSyncPositivePolarity;
    timing->verticalSyncConfig = mode->flags & FRB_MODE_NVSYNC ? 0 : kIOSyncPositivePolarity;
    timing->numLinks = 1;
    return kIOReturnSuccess;
}

IOReturn org_106power_RadeonOlandFramebuffer::getCurrentDisplayMode(IODisplayModeID *number, IOIndex *depth)
{
    if (number)
        *number = oland->currentMode() + FIRST_MODE;
    if (depth)
        *depth = 0;
    return kIOReturnSuccess;
}

IOReturn org_106power_RadeonOlandFramebuffer::getStartupDisplayMode(IODisplayModeID *number, IOIndex *depth)
{
    if (number)
        *number = oland->preferredMode() + FIRST_MODE;
    if (depth)
        *depth = 0;
    return kIOReturnSuccess;
}

IOReturn org_106power_RadeonOlandFramebuffer::setDisplayMode(IODisplayModeID number, IOIndex depth)
{
    UInt32 index = number - FIRST_MODE;

    if (depth || !oland->mode(index))
        return kIOReturnUnsupportedMode;
    return index == oland->currentMode() || oland->setMode(index) ? kIOReturnSuccess : kIOReturnIOError;
}

/* `channels` ramps, red first, of `count` values of `width` bits each */
IOReturn org_106power_RadeonOlandFramebuffer::setGammaTable(UInt32 channels, UInt32 count, UInt32 width, void *data)
{
    UInt16 ramps[3][256];
    UInt32 channel, i, at, value;

    if (!data || !count || (channels != 1 && channels != 3) || width < 8 || width > 16)
        return kIOReturnBadArgument;
    for (channel = 0; channel < 3; channel++)
        for (i = 0; i < 256; i++) {
            at = (channels == 3 ? channel * count : 0) + i * count / 256;
            value = width == 8 ? ((UInt8 *)data)[at] : ((UInt16 *)data)[at];
            ramps[channel][i] = (UInt16)(value << (16 - width));
        }
    oland->setRamps(ramps);
    return kIOReturnSuccess;
}

/* ---- the cursor ---------------------------------------------------------------------------------------------------------- */

IOReturn org_106power_RadeonOlandFramebuffer::getAttribute(IOSelect attribute, uintptr_t *value)
{
    if (attribute == kIOHardwareCursorAttribute && picture) {
        if (value)
            *value = 1;
        return kIOReturnSuccess;
    }
    return super::getAttribute(attribute, value);
}

/* a picture that the controller cannot take is drawn by the family */
IOReturn org_106power_RadeonOlandFramebuffer::setCursorImage(void *image)
{
    IOHardwareCursorDescriptor form;
    IOHardwareCursorInfo info;

    if (!picture)
        return kIOReturnUnsupported;
    bzero(&form, sizeof(form));
    form.majorVersion = kHardwareCursorDescriptorMajorVersion;
    form.minorVersion = kHardwareCursorDescriptorMinorVersion;
    form.width = form.height = CURSOR_SIDE;
    form.bitDepth = 32;
    bzero(&info, sizeof(info));
    info.majorVersion = kHardwareCursorInfoMajorVersion;
    info.minorVersion = kHardwareCursorInfoMinorVersion;
    info.hardwareCursorData = (UInt8 *)picture;
    if (convertCursorImage(image, &form, &info) && oland->setCursor(picture, info.cursorWidth, info.cursorHeight))
        return kIOReturnSuccess;
    oland->setCursor(0, 0, 0);
    return kIOReturnUnsupported;
}

IOReturn org_106power_RadeonOlandFramebuffer::setCursorState(SInt32 x, SInt32 y, bool visible)
{
    if (!picture)
        return kIOReturnUnsupported;
    oland->moveCursor(x, y, visible);
    return kIOReturnSuccess;
}

/* ---- the monitor --------------------------------------------------------------------------------------------------------- */

IOItemCount org_106power_RadeonOlandFramebuffer::getConnectionCount(void)
{
    return 1;
}

IOReturn org_106power_RadeonOlandFramebuffer::getAttributeForConnection(IOIndex connection, IOSelect attribute, uintptr_t *value)
{
    if (connection)
        return kIOReturnBadArgument;
    switch (attribute) {
    case kConnectionSupportsHLDDCSense:     /* asked with no place for a value */
        return kIOReturnSuccess;
    case kConnectionEnable:
        if (value)
            *value = 1;
        return kIOReturnSuccess;
    case kConnectionFlags:
        if (value)
            *value = 0;
        return kIOReturnSuccess;
    default:
        return super::getAttributeForConnection(connection, attribute, value);
    }
}

/* the card's list has only modes that it can set */
IOReturn org_106power_RadeonOlandFramebuffer::connectFlags(IOIndex connection, IODisplayModeID number, IOOptionBits *flags)
{
    if (connection || !flags)
        return kIOReturnBadArgument;
    if (!oland->mode(number - FIRST_MODE))
        return kIOReturnUnsupportedMode;
    *flags = kDisplayModeValidFlag | kDisplayModeSafeFlag;
    if (number == (IODisplayModeID)(oland->preferredMode() + FIRST_MODE))
        *flags |= kDisplayModeDefaultFlag;
    return kIOReturnSuccess;
}

bool org_106power_RadeonOlandFramebuffer::hasDDCConnect(IOIndex connection)
{
    UInt32 length;

    return !connection && oland->edid(&length) && length >= EDID_BLOCK;
}

IOReturn org_106power_RadeonOlandFramebuffer::getDDCBlock(IOIndex connection, UInt32 number, IOSelect type, IOOptionBits,
                                                          UInt8 *data, IOByteCount *length)
{
    UInt32 all;
    const UInt8 *edid = oland->edid(&all);

    if (connection || !data || !length)
        return kIOReturnBadArgument;
    if (!edid || type != kIODDCBlockTypeEDID || !number || number > all / EDID_BLOCK)
        return kIOReturnUnsupported;
    *length = min(*length, EDID_BLOCK);
    bcopy(edid + (number - 1) * EDID_BLOCK, data, *length);
    return kIOReturnSuccess;
}
