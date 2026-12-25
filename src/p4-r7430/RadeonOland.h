/*
 * RadeonOland: the driver of an AMD Radeon R7 430 (Oland, PCI 1002:6611) for Mac OS X on PowerPC, 32 and 64 bits.
 *
 * What the card is told comes from Firebrand's hardware library, which build.sh takes from its tree as it is; this class is the
 * library's way to the card and to the kernel. It follows Firebrand's FirebrandCore (kext/Firebrand/FirebrandCore.cpp). What Mac OS X
 * sees of the screen is RadeonOlandFramebuffer.h.
 * Firebrand: https://github.com/jbettcher-wg/firebrand, commit 8e912467f52328e5f64fee481fbf0699e4f454b1.
 *
 * Copyright (c) 2026 Jordan Bettcher
 * Copyright (c) 2026 106power
 * SPDX-License-Identifier: MIT
 */
#ifndef RADEON_OLAND_H
#define RADEON_OLAND_H

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>

extern "C" {
#include "frb_display.h"
#include "../shared/frb_mode.h"
}

#define CURSOR_SIDE     64                                  /* the picture of the controller's cursor is this wide and high */
#define CURSOR_BYTES    (CURSOR_SIDE * CURSOR_SIDE * 4)
#define EDID_BLOCK      128
#define MODES_MOST      32

class org_106power_RadeonOlandFramebuffer;

class org_106power_RadeonOland : public IOService
{
    OSDeclareDefaultStructors(org_106power_RadeonOland)

public:
    virtual IOService *probe(IOService *provider, SInt32 *score);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual bool terminate(IOOptionBits options = 0);

    /* what the library asks for */
    UInt32 readRegister(UInt32 offset);
    void writeRegister(UInt32 offset, UInt32 value);
    IOPCIDevice *device(void) { return card; }
    void say(const char *format, ...) __attribute__((format(printf, 2, 3)));
    void sayList(const char *format, va_list values);

    /* what the screen asks for. A mode is named by its place in the list; each of the list can be set */
    UInt32 modeCount(void) { return modes; }
    const struct frb_mode *mode(UInt32 index) { return index < modes ? &list[index] : 0; }
    UInt32 preferredMode(void) { return preferred; }
    UInt32 currentMode(void) { return current; }
    bool setMode(UInt32 index);
    UInt32 bytesPerRow(const struct frb_mode *mode) { return frb_display_align_pitch(mode->hdisplay, 32) * 4; }
    IODeviceMemory *screenMemory(void);
    const UInt8 *edid(UInt32 *length);
    void setRamps(const UInt16 ramps[3][256]);
    bool setCursor(const UInt32 *picture, UInt32 width, UInt32 height);
    void moveCursor(SInt32 x, SInt32 y, bool visible);

private:
    bool mapBars(void);
    const char *checkImage(const UInt8 *image, UInt32 length);
    bool imageFromCard(void);
    bool imageFromProperty(void);
    bool loadImage(void);
    void dropImage(void);
    bool pageForCard(void);
    bool startDisplay(bool bars);
    bool findModes(void);
    void fill(bool bars);
    void giveConsole(void);
    bool startScreen(void);
    void publish(void);
    void letGo(void);

    IOPCIDevice *card;
    IOMemoryMap *registerMap, *apertureMap;
    volatile UInt8 *registers;
    UInt8 *image;           /* the ROM's first image, in the ROM's order of bytes */
    UInt32 imageLength;
    const char *trouble;    /* what keeps the ROM from being used, for the registry */
    char *log;              /* all that was said, for the registry */
    UInt32 logLength;
    int stage;              /* the last stage that is done */
    struct frb_os os;
    struct frb_device library;

    IOLock *lock;               /* the display's: the window server and the cursor come from different threads */
    IOBufferMemoryDescriptor *page;     /* of the computer's memory: what the card finds where nothing is mapped for it */
    IODMACommand *pageForDevice;
    struct frb_connector *monitor;
    struct frb_mode list[MODES_MOST];
    UInt32 modes, preferred, current;
    UInt32 screen, screenBytes, cursor; /* places in the card's memory */
    org_106power_RadeonOlandFramebuffer *framebuffer;
};

#endif
